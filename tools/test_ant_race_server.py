# SPDX-License-Identifier: Apache-2.0
"""Tests of the reference race server and relay (provenance package
4c-server): tools/ant_race_server.py, tools/ant_race_relay.py, driven end to
end through tools/ant_race_sim.py (model devices, the real relay on a
simulated link, an untrusted network hop, the real scorer).

    python -m unittest tools.test_ant_race_server

Readings of section 12 this server takes (marked "(S<n>)" in the code):

  S1  "a keepalive echo has given a tight bracket" (12.2.6 ready): a
      verified echo of a keepalive; its half-width u is recorded beside it.
  S2  coverage starts at the first verified checkpoint of a boot's first
      session; a later session of the same boot joins through its opening
      statement as one merged interval (12.2.6).
  S3  a session whose verdict is "verification denied" or "clock out of
      policy" contributes no verified interval.
  S4  a terminal notice that could reach only a session still opening
      belongs to the slot's previous occupant and is not evaluated.
  S5  unscored time is a window verdict of its own ("unscored"), which
      makes the ride ineligible (R42, R44).
  S6  after the alignment's feasible set empties, it restarts from the
      mapping interval at that point so later windows are still judged.
  S7  g_sched follows the configured power channel's type when the session
      authenticates that channel (serving or signed sibling).
"""

import ast
import dataclasses
import json
import os
import pathlib
import random
import sys
import unittest
from types import SimpleNamespace
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_pages  # noqa: E402
import ant_provenance as pv  # noqa: E402
import ant_race_relay as relay  # noqa: E402
import ant_race_scorer as scorer  # noqa: E402
import ant_race_server as srv  # noqa: E402
import ant_race_sim as sim  # noqa: E402
import gen_provenance_vectors as g1  # noqa: E402

TOOLS = pathlib.Path(__file__).resolve().parent
US = srv.US
BAD = (srv.V_MISMATCH, srv.V_HELD, srv.V_UNSCORED)


# ── helpers ────────────────────────────────────────────────────────────────


def rx_page(line):
    """The page of an `rx` line, or None."""
    try:
        obj = json.loads(line)
    except ValueError:
        return None
    if obj.get("rec") != "rx":
        return None
    return bytes.fromhex(obj["p"])


def notice_type(p):
    if p is None or p[0] != pv.PAGE_SESSION or not p[1] & 0x80:
        return None
    return (p[1] >> 4) & 3


def is_final(p):
    return notice_type(p) == pv.NOTICE_FINAL


def is_echo(p):
    return notice_type(p) == pv.NOTICE_ECHO


def response(p):
    if p is None or p[0] != pv.PAGE_TRANSFER:
        return None
    return pv.decode_response_frame(p)


def dropper(pred, limit=None):
    """A hop tamper dropping `rx` lines whose page matches, at most
    `limit` times."""
    state = {"n": 0}

    def tamper(line, t_s):
        p = rx_page(line)
        if p is not None and pred(p, t_s) and \
                (limit is None or state["n"] < limit):
            state["n"] += 1
            return []
        return [line]
    tamper.state = state
    return tamper


def inflate(factor, start_s, end_s, accumulated=False):
    """A legacy-hop tamper scaling the instantaneous power the scorer sees
    on page 0x10 inside [start_s, end_s) (relay time). `accumulated` also
    scales the accumulated power's increments there (and carries the
    offset on), so the accumulated method (R160, a class 1 trainer) reads
    the same inflation."""
    acc = {}

    def tamper(line, t_s):
        obj = json.loads(line)
        if obj.get("rec") != "page":
            return [line]
        p = bytearray.fromhex(obj["p"])
        if p[0] != 0x10:
            return [line]
        inside = start_s <= t_s < end_s
        if accumulated:
            raw = p[4] | p[5] << 8
            out = raw if not acc else (acc["out"] + round(
                ((raw - acc["raw"]) & 0xFFFF) * (factor if inside else 1)))
            acc.update(raw=raw, out=out & 0xFFFF)
            p[4], p[5] = acc["out"] & 0xFF, acc["out"] >> 8
        if inside:
            w = int((p[6] | p[7] << 8) * factor)
            p[6], p[7] = w & 0xFF, w >> 8
        obj["p"] = bytes(p).hex()
        return [json.dumps(obj)]
    return tamper


def legacy_drop(start_s, end_s):
    def tamper(line, t_s):
        obj = json.loads(line)
        if obj.get("rec") == "page" and start_s <= t_s < end_s:
            return []
        return [line]
    return tamper


def race(specs, *, seed=1, gun=300, finish=None, run=None, pki=None,
         policy=None, setup=None, feeds=True, **kw):
    """Race fixture. Keep the historical instantaneous feed for the tests
    that edit instantaneous page bytes. Case 24 tests class selection."""
    if pki is not None:
        kw.setdefault("trust_ctx", pki.context())
    specs = [dataclasses.replace(spec, method="instantaneous")
             if spec.method is None and spec.legacy.get("tamper") else spec
             for spec in specs]
    w = sim.World(specs, seed=seed, policy=policy, **kw)
    if setup is not None:
        setup(w)
    if gun is not None:
        w.gun_at(gun)
    if finish is not None:
        for s in specs:
            w.finish_at(s.eid, finish)
    w.run(run or ((finish or 900) + 90))
    if feeds:
        w.finish_feeds()
    return w


def judged(w, eid):
    """The receipt the judge computes now, past the R157 latch: for tests
    that change the server's inputs (or mock the judge) after a final
    receipt to probe the judge, which w.receipt() no longer shows."""
    return srv._Judge(w.server, w.entrant(eid), w.now).receipt()


def verdicts(rc):
    out = {}
    for x in rc["windows"]:
        out[x["verdict"]] = out.get(x["verdict"], 0) + 1
    return out


class Base(unittest.TestCase):
    def genuine(self, w, eid):
        """Every verified checkpoint is the device's own latched value:
        nothing the relay did made a page verify that the device did not
        send."""
        rider = w.riders[eid]
        for vs in w.sessions(eid):
            if vs.opening is None:
                continue
            if vs.opening.manifest.boot_counter != \
                    rider.identity.boot_counter:
                continue
            for cp in vs.checkpoints:
                lt = rider.latched(cp.tick)
                self.assertIsNotNone(lt, cp)
                self.assertEqual(cp.accumulator, lt.energy % (1 << 32))
                self.assertEqual(cp.epoch, lt.epoch)

    def honest(self, w, eid, eligible=None, closed=True):
        """Honest users pay nothing: no charge to F or R, no denial, no
        finding, and (competition) eligible."""
        st = w.entrant(eid)
        why = [(r.index, r.ended, r.vs.verdicts, r.vs.f_used)
               for r in st.sessions]
        self.assertEqual(st.budget.used, 0, why)
        for r in st.sessions:
            self.assertEqual(r.vs.f_used, 0, why)
            self.assertNotIn(r.vs.verdict(), ("verification denied",
                                              "clock out of policy"), why)
        self.genuine(w, eid)
        rc = w.receipt(eid)
        # A finding is a window that costs eligibility: unscored time, or
        # sustained excess at or above the threshold. Short-window
        # discrepancies of an honest hold are "effort not verified".
        bad = [x for x in rc["windows"] if x["verdict"] == srv.V_UNSCORED
               or (x.get("sustained") or {}).get("ineligible")
               or (x["verdict"] in (srv.V_MISMATCH, srv.V_HELD) and
                   x["consequence"] != srv.V_EFFORT and
                   not x.get("sustained"))]
        self.assertEqual(bad, [], why)
        self.assertEqual(rc["eligibility"]["energy"], [])
        self.assertEqual(rc["eligibility"]["unscored"], 0)
        self.assertEqual(rc["eligibility"]["settings"], [])
        if closed:
            self.assertTrue(any(r.vs.close is not None
                                for r in st.sessions), why)
        if eligible is not None:
            self.assertEqual(rc["eligibility"]["eligible"], eligible,
                             rc["eligibility"])
        return rc


# ── 12.4.1, 12.4.2: binding and records ────────────────────────────────────


class TestBinding(Base):
    def world(self):
        return sim.World([sim.RiderSpec("E1"), sim.RiderSpec("E2")], seed=5)

    def hello(self, token, role="provenance"):
        return pv.format_record(pv.Hello(role, token, "test"))

    def test_unknown_or_foreign_token_or_role_changes_nothing(self):
        w = self.world()
        s = w.server
        e1 = w.riders["E1"].token
        s.handle_line("c1", self.hello(e1), 1)
        self.assertEqual(s.conns["c1"], ("E1", "provenance"))
        s.handle_line("c9", self.hello(bytes(16)), 2)       # unknown
        s.handle_line("c8", self.hello(e1, "legacy"), 3)    # wrong role
        self.assertNotIn("c9", s.conns)
        self.assertNotIn("c8", s.conns)
        self.assertEqual(s.entrants["E1"].conn, "c1")
        self.assertEqual(s.stats["hello_refused"], 2)

    def test_a_new_hello_replaces_the_old_connection(self):
        w = self.world()
        s = w.server
        e1 = w.riders["E1"].token
        s.handle_line("c1", self.hello(e1), 1)
        s.handle_line("c2", self.hello(e1), 2)
        self.assertNotIn("c1", s.conns)
        self.assertEqual(s.entrants["E1"].conn, "c2")
        ch = w.riders["E1"].channel
        s.handle_line("c1", pv.format_record(pv.Rx(0, ch, bytes(
            [0xF5]) + bytes(7), 0)), 3)
        self.assertEqual(s.stats["unbound"], 1)

    def test_seq_not_above_last_is_dropped_and_a_jump_is_relay_loss(self):
        w = self.world()
        s = w.server
        e1 = w.riders["E1"]
        s.handle_line("c1", self.hello(e1.token), 1)
        page = bytes([0xF6, 0x80, 0, 0, 0, 0, 0, 0])   # a stray frame
        for i, seq in enumerate((0, 1, 1, 0, 5)):
            s.handle_line("c1", pv.format_record(pv.Rx(seq, e1.channel,
                                                       page, 0)), 10 + i)
        st = s.entrants["E1"]
        self.assertEqual(st.stats["rx_out_of_order"], 2)
        self.assertEqual(st.stats["rx_relay_lost"], 3)
        self.assertEqual(st.stats["rx"], 3)

    def test_malformed_records_are_counted_and_consume_no_seq(self):
        w = self.world()
        s = w.server
        e1 = w.riders["E1"]
        s.handle_line("c1", self.hello(e1.token), 1)
        for bad in ('{"rec":"rx","seq":0}', 'not json', '{"rec":"rx",'
                    '"seq":0,"seq":1,"ch":{"dev":1,"type":11,"tt":5},'
                    '"p":"f500000000000000","rt":0}'):
            s.handle_line("c1", bad, 2)
        self.assertEqual(s.stats["malformed"], 3)
        s.handle_line("c1", pv.format_record(pv.Rx(0, e1.channel, bytes(
            [0xF6, 0x80]) + bytes(6), 0)), 3)
        self.assertEqual(s.entrants["E1"].stats["rx"], 1)
        self.assertEqual(s.entrants["E1"].stats["rx_relay_lost"], 0)

    def test_an_over_long_record_is_malformed_and_the_next_is_taken(self):
        """Valid JSON over 4096 bytes is refused undecoded, on a relay
        connection and on a feed; the next record is taken."""
        w = self.world()
        s, e1 = w.server, w.server.entrants["E1"]
        hello = self.hello(e1.cfg.token)
        feed = pv.format_record(pv.Feed(pv.REFERENCE_FEED, "instantaneous",
                                        "E1", 0))
        name = e1.cfg.feed.name

        def long(line, size):
            return line.replace("{", "{" + " " * (size - len(line)), 1)
        for as_sent in (str, str.encode):
            s.handle_line("c1", as_sent(long(hello, 4097)), 1)
            s.handle_feed_line(name, as_sent(long(feed, 4097)), 1)
        self.assertEqual(s.stats["malformed"], 2)
        self.assertEqual(e1.feed.stats["malformed"], 2)
        self.assertIsNone(e1.conn)
        self.assertIsNone(e1.feed.header)
        s.handle_line("c1", long(hello, 4096), 1)
        s.handle_feed_line(name, long(feed, 4096), 1)
        self.assertEqual(e1.conn, "c1")
        self.assertIsNotNone(e1.feed.header)

    def test_the_relay_clock_never_places_anything(self):
        """12.4.2: the server stamps arrivals with its own clock; `rt` is
        the relay's claim. Two identical rides with relay clocks 10^6 s
        apart give the same verified checkpoints and arrivals."""
        out = []
        for offset in (0, 10 ** 9):
            w = sim.World([sim.RiderSpec("E1")], seed=9)
            w.riders["E1"]._relay_ms = (lambda w=w, o=offset:
                                        sim.server_us(w.T) // 1000 + o)
            w.run(300)
            out.append([c.to_obj() for c in w.sessions("E1")[0].checkpoints])
        self.assertTrue(out[0])
        self.assertEqual(out[0], out[1])

    def test_rx_on_another_channel_is_ignored(self):
        w = self.world()
        s = w.server
        e1 = w.riders["E1"]
        s.handle_line("c1", self.hello(e1.token), 1)
        s.handle_line("c1", pv.format_record(pv.Rx(
            0, pv.Channel(9, 0x0B, 5), bytes([0xF5]) + bytes(7), 0)), 2)
        self.assertEqual(s.entrants["E1"].stats["rx_other_channel"], 1)


# ── the relay core ─────────────────────────────────────────────────────────


class TestRelay(unittest.TestCase):
    def setUp(self):
        self.to_server, self.to_scorer = [], []
        self.link = sim.SimLink(pv.Channel(7, 0x0B, 5))
        self.relay = relay.Relay(bytes(16), self.link, self.to_server.append,
                                 self.to_scorer.append, clock=lambda: 12345)

    def test_send_becomes_one_acked_frame_and_a_sent_record(self):
        self.relay.hello_server()
        frame = pv.split_request(pv.OP_GET_CERT, 3, pv.get_cert_payload())[0]
        self.relay.handle_server_line(pv.format_record(pv.Send(
            42, pv.Channel(7, 0x0B, 5), frame)))
        got = []
        self.link.attempt(got.append, lambda t: False, 0.0)
        self.assertEqual(got, [frame])
        sent = pv.parse_record(self.to_server[-1])
        self.assertEqual((sent.id, sent.result, sent.rt), (42, "acked",
                                                           12345))

    def test_failed_after_link_attempts(self):
        frame = pv.split_request(pv.OP_GET_CERT, 3, pv.get_cert_payload())[0]
        self.relay.handle_server_line(pv.format_record(pv.Send(
            1, pv.Channel(7, 0x0B, 5), frame)))
        for _ in range(relay.LINK_ATTEMPTS):
            self.link.attempt(lambda f: None, lambda t: True, 0.0)
        self.assertEqual(pv.parse_record(self.to_server[-1]).result,
                         "failed")

    def test_provenance_pages_to_the_server_others_to_the_scorer(self):
        self.relay.hello_server()
        self.relay.hello_scorer()
        ch = pv.Channel(7, 0x0B, 5)
        for page in (bytes([0xF5]) + bytes(7), bytes([0x10]) + bytes(7),
                     bytes([0xF6]) + bytes(7), bytes([0x50]) + bytes(7)):
            self.link.on_broadcast(ch, page)
        rx = [pv.parse_record(x) for x in self.to_server[1:]]
        pages = [pv.parse_record(x) for x in self.to_scorer[1:]]
        self.assertEqual([r.seq for r in rx], [0, 1])
        self.assertEqual([r.p[0] for r in rx], [0xF5, 0xF6])
        self.assertEqual([r.seq for r in pages], [0, 1])
        self.assertEqual([r.p[0] for r in pages], [0x10, 0x50])
        self.relay.hello_server()                  # a new sequence space
        self.link.on_broadcast(ch, bytes([0xF5]) + bytes(7))
        self.assertEqual(pv.parse_record(self.to_server[-1]).seq, 0)

    def test_malformed_server_lines_are_counted(self):
        for bad in ("{", '{"rec":"send","id":1}', '{"rec":"hello"}'):
            self.relay.handle_server_line(bad)
        self.relay.handle_server_line(pv.format_record(pv.Sent(1, "acked",
                                                               0)))
        self.assertEqual(self.relay.stats.malformed, 3)
        self.assertEqual(self.relay.stats.ignored, 1)
        self.assertEqual(self.link.q, collections_deque())


class TestRelayLoop(unittest.TestCase):
    def test_a_slow_radio_holds_the_server_back(self):
        """A server that sends far faster than the radio: the relay reads
        no further ahead than its limits, keeps the radio served, and
        sends every frame in order."""
        ch, total = pv.Channel(7, 0x0B, 5), 3000
        frames = [bytes([0xF6]) + i.to_bytes(7, "big") for i in range(total)]
        data = "".join(pv.format_record(pv.Send(i, ch, f))
                       for i, f in enumerate(frames)).encode()
        taken = [0]

        def recv(n):
            chunk = data[taken[0]:taken[0] + n]
            taken[0] += len(chunk)
            return chunk
        got, ahead, waiting, steps = [], [], [], []

        class SlowLink(sim.SimLink):
            def pending(self):
                return len(self.q)

            def pump(self, _timeout):
                handled = r.stats.server_records
                steps.append(handled)
                ahead.append(data.count(b"\n", 0, taken[0]) - handled)
                waiting.append(self.pending())
                self.on_broadcast(ch, bytes([0xF5]) + bytes(7))
                self.attempt(got.append, lambda _t: False, 0.0)

        out = []
        r = relay.Relay(bytes(16), SlowLink(ch), out.append)
        relay.run(r, SimpleNamespace(recv=recv))
        self.assertEqual(r.stats.sends, total)
        self.assertLessEqual(max(waiting), relay.PENDING_MAX)
        # The reader also holds one socket read of lines.
        self.assertLessEqual(max(ahead), relay.LINES_MAX +
                             data.count(b"\n", 0, 4096) + 2)
        self.assertLessEqual(max(b - a for a, b in zip(steps, steps[1:])),
                             relay.LINES_PER_PUMP)
        self.assertEqual(r.stats.rx, len(steps))       # one page per pump
        self.assertGreaterEqual(len(got), total - relay.PENDING_MAX)
        self.assertEqual(got, frames[:len(got)])


def collections_deque():
    import collections
    return collections.deque()


# ── the scored feed and its origin (12.2.7, 12.4.4) ────────────────────────


class TestFeedOrigin(Base):
    def run_with(self, feed, pki=None, seconds=500):
        return race([sim.RiderSpec("E1", feed=feed, identity=None if pki is
                                   None else pki.device())],
                    gun=100, finish=seconds, pki=pki)

    def test_only_the_reference_live_feed_from_the_platform_is_scored(self):
        pki = sim.make_pki()
        cases = [
            (srv.FeedInput("f", produced_as=srv.PRODUCED_RECORDING,
                           declared="client recording"),
             "not scored in milestone 1"),
            (srv.FeedInput("f", produced_as=srv.PRODUCED_AGGREGATES,
                           declared="aggregates"),
             "not scored in milestone 1"),
            (srv.FeedInput("f", produced_as=srv.PRODUCED_UNKNOWN,
                           declared="unknown"), "not scored"),
            (srv.FeedInput("f", obtained_from=srv.OBTAINED_RIDER),
             "rider-side input"),
            (srv.FeedInput("f", declared="something else"), "declared"),
            (srv.FeedInput("f", clock_offset_ms=5), "clock offset"),
        ]
        for feed, why in cases:
            with self.subTest(why=why, produced=feed.produced_as):
                w = self.run_with(feed, pki=pki, seconds=300)
                rc = w.receipt("E1")
                self.assertFalse(rc["origin"]["accepted"])
                self.assertIn(why, rc["origin"]["refused"])
                self.assertFalse(rc["origin"]["scored_power_verified"])
                self.assertFalse(rc["eligibility"]["eligible"])
                self.assertEqual(rc["windows"], [])
                self.assertEqual(rc["origin"]["obtained_from"],
                                 feed.obtained_from)
        w = self.run_with(srv.FeedInput("f"), pki=pki, seconds=300)
        self.assertTrue(w.receipt("E1")["origin"]["accepted"])

    def test_competition_refuses_anything_obtained_through_the_rider(self):
        pki = sim.make_pki()
        w = self.run_with(srv.FeedInput(
            "f", obtained_from=srv.OBTAINED_RIDER, declared="rider copy"),
            pki=pki, seconds=300)
        self.assertIn("rider-side", w.receipt("E1")["origin"]["refused"])
        s = w.server
        st = s.entrants["E1"]
        st.feed.input = srv.FeedInput("f", obtained_from=srv.OBTAINED_RIDER,
                                      declared="rider copy")
        self.assertIn("competition", s._feed_refusal(st, pv.Feed(
            "rider copy", "instantaneous", "E1", 0)))

    def test_a_feed_naming_another_entrant_is_refused(self):
        w = sim.World([sim.RiderSpec("E1")], seed=2)
        st = w.server.entrants["E1"]
        self.assertIn("another entrant", w.server._feed_refusal(
            st, pv.Feed(pv.REFERENCE_FEED, "instantaneous", "E2", 0)))

    def test_a_noisy_feed_is_bounded_and_costs_only_its_own_entrant(self):
        """E1's feed sends every sample ten times under new numbers. Only
        E1 reaches the limit: its later time is unscored. E2's receipt is
        the one it gets beside a quiet E1."""
        pki = sim.make_pki()
        riders = {e: pki.device() for e in ("E1", "E2")}

        def noisy(w):
            orig, seq = w._feed, [0]

            def feed(name, rec):
                if rec.get("rec") != "sample" or \
                        name != w.entrant("E1").cfg.feed.name:
                    return orig(name, rec)
                for _ in range(10):
                    orig(name, dict(rec, seq=seq[0]))
                    seq[0] += 1
            w._feed = feed

        def ride(setup):
            w = race([sim.RiderSpec(e, identity=i) for e, i in
                      riders.items()], gun=100, finish=500, pki=pki,
                     setup=setup)
            return w, w.receipt("E1"), w.receipt("E2")
        with mock.patch.object(srv, "FEED_SAMPLES_MAX", 5000):
            _w, quiet, alone = ride(None)
            w, rc, other = ride(noisy)
        self.assertEqual(quiet["eligibility"]["unscored"], 0)
        self.assertEqual(len(w.entrant("E1").feed.samples), 5000)
        self.assertGreater(rc["feed_counts"]["over_limit"], 0)
        self.assertGreater(rc["eligibility"]["unscored"], 0)
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertTrue(other["eligibility"]["eligible"])
        self.assertNotIn("over_limit", other["feed_counts"])
        for k in ("windows", "boundaries", "eligibility", "coverage"):
            self.assertEqual(other[k], alone[k], k)

    def test_a_day_long_feed_is_kept_whole(self):
        """24 hours of pages, each up to 150 ms late, through the reference
        scorer: every sample is kept, with its scored and held energy. A
        late page adds a held sample, so there are more than four a second."""
        s = sim.World([sim.RiderSpec("E1")], seed=5).server
        fs = s.entrants["E1"].feed
        ch = s.entrants["E1"].cfg.channel
        total = {True: 0, False: 0}

        def emit(rec):
            if rec["rec"] == "sample":
                total[rec["fresh"]] += rec["w"] * rec["dt"]
            s.handle_feed_line(fs.input.name, json.dumps(rec), 0)
        sc = scorer.Scorer(scorer.ScorerConfig(
            scorer.Channel(ch.dev, ch.type, ch.tt),
            scorer.METHOD_INSTANTANEOUS, "E1", {"00" * 16: "E1"}),
            emit, clock=lambda: 0)
        sc.handle_record({"rec": "hello", "v": 1, "role": "legacy",
                          "token": "00" * 16, "relay": "test"}, now=0)
        rng, first, now = random.Random(5), None, 0
        for i in range(24 * 3600 * 32768 // 8182):
            now = i * 8182 * 1000 // 32768 + rng.randrange(150)
            first = now if first is None else first
            page = ant_pages.encode_power_std(i & 0xFF, 90, 0, 200 + i % 7)
            sc.handle_record({"rec": "page", "seq": i, "ch": ch.to_obj(),
                              "p": page.hex()}, now=now)
        sc.finish(now)
        self.assertGreater(sc.stats["samples"], 4.5 * 24 * 3600)
        self.assertEqual(fs.stats["samples"], sc.stats["samples"])
        self.assertNotIn("over_limit", fs.stats)
        tr = srv.ScoredTrace(fs.samples, True)
        a, b = first * 1000, now * 1000
        self.assertAlmostEqual(tr.energy(a, b),
                               sum(total.values()) / 1000, places=2)
        self.assertAlmostEqual(tr.held(a, b)[1], total[False] / 1000,
                               places=2)
        self.assertEqual(tr.unscored(a, b), (0, False))

    def test_unscored_time_fails_closed(self):
        """R42, R44: a malformed scored feed leaves a span with no valid
        sample; a window holding it is never a pass, and the ride is
        ineligible. Malformed lines are counted and consume no seq."""
        pki = sim.make_pki()

        def setup(w):
            orig = w._feed

            def feed(name, rec):
                if rec.get("rec") == "sample" and \
                        700_000 <= rec["t0"] - 10 ** 6 < 705_000:
                    w.server.handle_feed_line(name, "{bad", w.now)
                    return
                orig(name, rec)
            w._feed = feed
        w = race([sim.RiderSpec("E1", identity=pki.device())], gun=100,
                 finish=900, pki=pki, setup=setup)
        rc = w.receipt("E1")
        self.assertGreater(rc["eligibility"]["unscored"], 0)
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertGreater(rc["feed_counts"]["malformed"], 0)
        self.assertGreater(rc["feed_counts"]["feed_lost"], 0)
        self.assertEqual(rc["feed_counts"].get("out_of_order", 0), 0)


# ── honest rides: loss costs nothing (goal 3) ──────────────────────────────


class TestHonestLoss(Base):
    def test_scattered_5_to_8_percent(self):
        pki = sim.make_pki()
        for p, carriage, seed in ((0.05, "0x0B", 1), (0.08, "0x0B", 2),
                                  (0.06, "fec", 3), (0.08, "fec", 4)):
            with self.subTest(p=p, carriage=carriage):
                serving, sibling = g1.SERVING, g1.SIBLING
                if carriage == "fec":
                    serving, sibling = sibling, serving
                w = race([sim.RiderSpec(
                    "E1", identity=pki.device(serving=serving,
                                              sibling=sibling),
                    carriage=carriage,
                    loss=sim.Loss(seed=seed, scattered=p))], seed=seed,
                    gun=200, finish=1500, pki=pki)
                rc = self.honest(w, "E1", eligible=True)
                self.assertFalse(rc["coverage"]["insufficient"])
                # Steady power: not even a short window disagrees.
                self.assertFalse({srv.V_MISMATCH, srv.V_HELD} &
                                 set(verdicts(rc)), verdicts(rc))

    def test_clustered_at_crossings_and_on_a_sprint_end_and_a_coast(self):
        pki = sim.make_pki()

        def power(t):
            return 1000 if 600 <= t < 615 else 0 if 700 <= t < 730 else 240
        for seed in (11, 12):
            with self.subTest(seed=seed):
                w = race([sim.RiderSpec(
                    "E1", identity=pki.device(), power=power,
                    loss=sim.Loss(seed=seed, scattered=0.06, crossings=True,
                                  clusters=((612, 5, 0.7), (705, 10, 0.6))))],
                    seed=seed, gun=200, finish=1300, pki=pki)
                self.honest(w, "E1", eligible=True)

    def test_an_honest_hour_with_intervals_stays_eligible(self):
        """Power steps every minute and 6 % loss: short windows may carry
        held-value over-credit ("effort not verified"); eligibility never
        moves and nothing is charged."""
        pki = sim.make_pki()
        w = race([sim.RiderSpec(
            "E1", identity=pki.device(),
            power=lambda t: 320 if int(t // 60) % 2 else 180,
            loss=sim.Loss(seed=21, scattered=0.06, crossings=True))],
            seed=21, gun=300, finish=3600, pki=pki)
        st = w.entrant("E1")
        self.assertEqual(st.budget.used, 0)
        self.genuine(w, "E1")
        rc = w.receipt("E1")
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])
        for x in rc["windows"]:
            if x["verdict"] in (srv.V_MISMATCH, srv.V_HELD):
                self.assertEqual(x["consequence"], srv.V_EFFORT, x)


# ── R86: the release ───────────────────────────────────────────────────────


class TestRelease(Base):
    def rel(self, w):
        r = w.entrant("E1").sessions[-1]
        return r, r.release_sent_at, r.close_verified_at

    def test_release_follows_the_echo_and_final_page_at_once(self):
        w = race([sim.RiderSpec("E1")], gun=100, finish=500)
        r, rel, cv = self.rel(w)
        self.assertIsNotNone(rel)
        self.assertGreaterEqual(rel, cv)
        self.assertLess(rel - cv, US)
        self.assertEqual(r.vs.finish(), "verified")
        self.assertEqual(r.vs.release_counter, r.vs.close_counter + 1)

    def test_release_after_the_settle_wait_when_the_final_never_comes(self):
        """Every final page lost: the release goes 10 s (settle_s) after
        the close verified, never before; the close is repeated in the
        wait; the signed close bounds the finish ("resolution not met")."""
        w = race([sim.RiderSpec("E1", up={"tamper": dropper(
            lambda p, t: is_final(p))})], gun=100, finish=500)
        r, rel, cv = self.rel(w)
        self.assertIsNotNone(rel)
        self.assertGreaterEqual(rel - cv, 10 * US)
        self.assertLess(rel - cv, 11 * US)
        self.assertEqual(r.vs.finish(), srv.V_RESOLUTION)
        rc = w.receipt("E1")
        self.assertEqual(rc["finish"]["bounded_by"], "close")
        self.assertEqual(rc["eligibility"]["energy"], [])
        repeats = sum(1 for e in r.vs.log if e[1] == "repeat" and
                      e[0] > r.vs.sent[r.vs.close_counter].first_send)
        self.assertGreater(repeats, 0)

    def test_a_close_repeat_pulls_a_lost_final_page_inside_the_wait(self):
        """The first copies of the final page are lost; a repeated close is
        answered with the stored echo and final page, and the release goes
        as soon as they verify, before the settle wait ends."""
        drop = dropper(lambda p, t: is_final(p), limit=3)
        w = race([sim.RiderSpec("E1", up={"tamper": drop})], gun=100,
                 finish=500)
        r, rel, cv = self.rel(w)
        self.assertEqual(r.vs.finish(), "verified")
        self.assertLess(rel - cv, 10 * US)

    def test_no_release_without_a_complete_close(self):
        """Every close frame lost: no release is ever sent (12.1.10 rule 7:
        the release follows the close received complete)."""
        w = race([sim.RiderSpec("E1", up={"tamper": dropper(
            lambda p, t: response(p) is not None and
            response(p).kind == pv.KIND_CLOSE)})], gun=100, finish=500,
            run=900)
        r = w.entrant("E1").sessions[-1]
        self.assertIsNone(r.vs.release_counter)
        self.assertIsNone(r.release_sent_at)
        rc = w.receipt("E1")
        self.assertEqual(rc["sessions"][-1]["closure"], srv.V_NO_CLOSURE)
        self.assertTrue(rc["energy_coverage"][-1]["tail_unverified"])


# ── a slow relay: a RESEND round trip longer than the 30 s hold ────────────


class TestSlowRelay(Base):
    def slow(self, index, seed=31):
        """17 s each way (a 34 s round trip); the opening statement's
        frame `index` lost on its first pass."""
        drop = dropper(lambda p, t: response(p) is not None and
                       response(p).kind == pv.KIND_STATEMENT and
                       response(p).index == index, limit=1)
        return race([sim.RiderSpec("E1", up={"delay_s": 17.0,
                                             "tamper": drop},
                                   down={"delay_s": 17.0})],
                    seed=seed, gun=None, run=1800, feeds=False), drop

    def test_a_late_loss_recovers_by_requesting_the_object_again(self):
        w, drop = self.slow(24)
        self.assertEqual(drop.state["n"], 1)
        st = w.entrant("E1")
        # The RESEND reached the device after its hold: "object not held",
        # the open is abandoned (no charge) and a new one succeeds.
        self.assertEqual(st.stats["objects_lost"], 1, st.notes)
        # Phase B audit LOW: the unauthenticated NOT_HELD no longer jumps
        # the statement to its RESEND cap; the server spends its RESENDs
        # (each answered NOT_HELD) and the object timeout ends the open,
        # about 128 s later than the jump did on this 34 s round trip.
        self.assertGreaterEqual(st.stats["status_2"], 1)
        self.assertEqual(len(st.sessions), 2)
        active = [r for r in st.sessions if r.vs.state == "active"]
        self.assertTrue(active, st.notes)
        self.assertGreater(len(active[-1].vs.checkpoints), 10)
        self.assertEqual(st.budget.used, 0)
        for r in st.sessions:
            self.assertFalse(r.vs.denied)
        self.assertIsNotNone(active[-1].ready_at)
        self.genuine(w, "E1")

    def test_an_early_loss_is_repaired_by_resend_inside_the_hold(self):
        w, drop = self.slow(3)
        st = w.entrant("E1")
        self.assertEqual(len(st.sessions), 1, st.notes)
        self.assertGreater(st.stats["resends"], 0)
        self.assertEqual(st.budget.used, 0)
        self.assertGreater(len(st.sessions[0].vs.checkpoints), 10)


    def test_reused_transfer_toggle_keeps_the_resend_cooldown(self):
        from unittest import mock

        world = sim.World([sim.RiderSpec("E1")], seed=1)
        server, st = world.server, world.entrant("E1")
        key = (pv.KIND_CERT, 0)
        resend_at = 100 * US
        old_frame = pv.ResponseFrame(*key, 3, b"before").encode()
        server._response(st, old_frame, resend_at - US)
        part = st.partials[key]
        part.resends = 3
        part.last_resend = resend_at
        part.resend_queued = 2
        part.resend_interval_us = 5 * US

        new_frame = pv.ResponseFrame(*key, 3, b"update").encode()
        server._response(st, new_frame, resend_at + US)
        part = st.partials[key]
        self.assertEqual(part.parts, {3: b"update"})
        self.assertEqual(part.resends, 0)
        self.assertEqual(part.first_pass_frames, 1)
        with mock.patch.object(server, "_send", return_value=True) as send:
            server._objects(st, resend_at + 14 * US)
            send.assert_not_called()
            server._objects(st, resend_at + 15 * US)
            send.assert_called_once()


# ── two slots, reopen after close, outages ─────────────────────────────────


class TestSessions(Base):
    def test_two_slots(self):
        def setup(w):
            w.server.request_sessions("E1", 2)
        w = race([sim.RiderSpec("E1", loss=sim.Loss(seed=4,
                                                    scattered=0.05))],
                 gun=200, finish=1100, setup=setup)
        st = w.entrant("E1")
        opened = [r for r in st.sessions if r.vs.opening is not None]
        self.assertEqual(sorted(r.vs.slot for r in opened), [0, 1])
        for r in opened:
            self.assertGreater(len(r.vs.checkpoints), 20)
            self.assertIsNotNone(r.vs.close)
            self.assertIsNotNone(r.vs.release_counter)
        self.honest(w, "E1")

    def test_reopen_after_close_reuses_the_released_slot(self):
        def setup(w):
            w.at_time(500, lambda: w.server.close_entrant("E1", w.now))
            w.at_time(560, lambda: w.server.rejoin("E1", w.now))
        w = race([sim.RiderSpec("E1", loss=sim.Loss(seed=6,
                                                    scattered=0.06))],
                 gun=200, finish=1200, setup=setup)
        st = w.entrant("E1")
        opened = [r for r in st.sessions if r.vs.opening is not None]
        self.assertEqual(len(opened), 2, st.notes)
        self.assertEqual(opened[0].vs.slot, opened[1].vs.slot)
        for r in opened:
            self.assertIsNotNone(r.vs.close)
        self.honest(w, "E1")
        rc = w.receipt("E1")
        bridges = [i for i in rc["intervals"] if "placement" in
                   i.get("cause", "")]
        self.assertEqual(len(bridges), 1)

    def test_an_outage_inside_the_idle_timeout_keeps_the_session(self):
        def setup(w):
            r = w.riders["E1"]
            w.at_time(500, r.disconnect)
            w.at_time(650, r.connect)
        w = race([sim.RiderSpec("E1", loss=sim.Loss(seed=8,
                                                    scattered=0.05))],
                 gun=200, finish=1100, setup=setup)
        st = w.entrant("E1")
        self.assertEqual(len(st.sessions), 1, st.notes)
        self.honest(w, "E1")
        rc = w.receipt("E1")
        self.assertEqual(len(rc["outages"]), 1)
        self.assertTrue(any(i.get("cause") == "gap"
                            for i in rc["intervals"]))
        self.assertFalse(rc["coverage"]["insufficient"])

    def test_the_outage_history_is_bounded(self):
        """A relay that reconnects without end: the receipt keeps the
        latest outages, counts the rest, and shows the one now open."""
        w = sim.World([sim.RiderSpec("E1")], seed=5)
        s, extra = w.server, 50
        hello = pv.format_record(pv.Hello("provenance",
                                          w.riders["E1"].token, "test"))
        for now in range(1, srv.OUTAGES_MAX + extra + 2):
            s.handle_line("c%d" % now, hello, now)
        rc = s.receipt("E1")
        self.assertEqual(len(rc["outages"]), srv.OUTAGES_MAX)
        self.assertEqual(rc["outages"][-1], [now, now])
        self.assertEqual(rc["counts"]["outages_omitted"], extra)
        s.disconnect("c%d" % now, now + 1)
        rc = s.receipt("E1")
        self.assertEqual(len(rc["outages"]), srv.OUTAGES_MAX)
        self.assertEqual(rc["outages"][-1], [now + 1, None])
        self.assertEqual(rc["counts"]["outages_omitted"], extra + 1)
        s.handle_line("back", hello, now + 9)
        self.assertEqual(s.receipt("E1")["outages"][-1], [now + 1, now + 9])

    def test_a_longer_outage_reopens_in_the_same_boot(self):
        def setup(w):
            r = w.riders["E1"]
            w.at_time(500, r.disconnect)
            w.at_time(920, r.connect)
        w = race([sim.RiderSpec("E1")], gun=200, finish=1500, setup=setup)
        st = w.entrant("E1")
        opened = [r for r in st.sessions if r.vs.opening is not None]
        self.assertGreaterEqual(len(opened), 2, st.notes)
        self.assertEqual(st.budget.used, 0)
        rc = w.receipt("E1")
        self.assertFalse(rc["flags"]["reboot"])
        bridges = [i for i in rc["intervals"] if "placement" in
                   i.get("cause", "")]
        self.assertEqual(len(bridges), 1)
        self.assertLess(rc["coverage"]["not_covered_s"], 1.0)

    def test_a_reboot_inside_the_outage_is_not_covered_and_flagged(self):
        def setup(w):
            r = w.riders["E1"]
            w.at_time(500, r.disconnect)
            w.at_time(600, r.reboot)
            w.at_time(700, r.connect)
        w = race([sim.RiderSpec("E1")], gun=200, finish=1300, setup=setup)
        rc = w.receipt("E1")
        self.assertTrue(rc["flags"]["reboot"])
        self.assertEqual(len(rc["reboots"]), 1)
        self.assertGreater(rc["coverage"]["not_covered_s"], 100)
        self.assertEqual(w.entrant("E1").budget.used, 0)


# ── a hostile relay can deny verification, never produce it (goal 1) ───────


class TestHostileRelay(Base):
    def test_drop_reorder_duplicate_delay_never_verify_a_wrong_page(self):
        for seed, kw in ((41, dict(drop=0.1, dup=0.1, reorder=0.1,
                                   jitter_s=1.0)),
                         (42, dict(reorder=0.3, dup=0.3)),
                         (43, dict(holds=((400, 430), (700, 760))))):
            with self.subTest(seed=seed, **{k: str(v) for k, v in
                                            kw.items()}):
                w = race([sim.RiderSpec("E1", up=dict(kw), down=dict(kw))],
                         seed=seed, gun=200, finish=1000)
                self.genuine(w, "E1")
                for vs in w.sessions("E1"):
                    self.assertNotEqual(vs.verdict(), "clock out of policy")

    def test_rewritten_pages_are_charged_and_never_verify(self):
        rng = random.Random(5)

        def flip(line, t_s):
            p = rx_page(line)
            if p is not None and p[0] == pv.PAGE_SESSION and \
                    rng.random() < 0.3:
                obj = json.loads(line)
                b = bytearray(p)
                b[rng.randrange(1, 8)] ^= 1 << rng.randrange(8)
                obj["p"] = bytes(b).hex()
                return [json.dumps(obj)]
            return [line]
        w = race([sim.RiderSpec("E1", up={"tamper": flip})], gun=200,
                 finish=1400)
        self.genuine(w, "E1")
        st = w.entrant("E1")
        self.assertGreater(st.budget.used, 0)

    def test_a_forged_page_flood_ends_in_denial_and_verifies_nothing(self):
        """Every genuine checkpoint preceded by three copies with forged
        tags (each has candidates, so each is evaluated and charged)."""
        rng = random.Random(9)

        def setup(w):
            r = w.riders["E1"]
            orig = r.relay.on_broadcast

            def forge(ch, page):
                if page[0] == pv.PAGE_SESSION and not page[1] & 0x80 and                         w.T > sim.counts(300):
                    for _ in range(3):
                        orig(ch, page[:4] + bytes(rng.randrange(256)
                                                  for _ in range(4)))
                orig(ch, page)
            r.link.on_broadcast = forge
        w = race([sim.RiderSpec("E1")], gun=200, finish=900, setup=setup)
        self.genuine(w, "E1")
        st = w.entrant("E1")
        self.assertTrue(st.budget.exhausted or any(
            r.vs.denied for r in st.sessions))
        rc = w.receipt("E1")
        self.assertFalse(rc["eligibility"]["eligible"])
        denied = [r.index for r in st.sessions if r.vs.denied]
        self.assertFalse([i for i in rc["intervals"]
                          if i["session"] in denied])

    def test_an_injected_certificate_of_another_device_is_ignored(self):
        other = sim.make_pki().device()
        frames = pv.split_object(pv.KIND_CERT, 1, 0, other.cert_bytes)

        def setup(w):
            r = w.riders["E1"]
            for i, f in enumerate(frames):
                r.injected_pages.append((sim.counts(200 + i), f))
        w = race([sim.RiderSpec("E1")], gun=None, run=400, setup=setup,
                 feeds=False)
        st = w.entrant("E1")
        self.assertEqual(st.cert.public_key,
                         w.riders["E1"].identity.certificate.public_key)
        self.assertGreater(st.stats["cert_unwanted"], 0)

    def test_a_relay_that_delivers_nothing_produces_nothing(self):
        """The relay drops every request (and answers "acked"): six probes,
        "no provenance", no session, nothing verified."""
        def never(line, t_s):
            obj = json.loads(line)
            if obj.get("rec") == "send":
                return []
            return [line]

        def setup(w):
            r = w.riders["E1"]
            orig = r.relay.handle_server_line

            def fake(line):
                rec = pv.parse_record(line)
                r.relay.server_out(pv.format_record(pv.Sent(rec.id, "acked",
                                                            0)))
            r.relay.handle_server_line = fake
            del orig
        w = race([sim.RiderSpec("E1")], gun=None, run=200, setup=setup,
                 feeds=False)
        st = w.entrant("E1")
        self.assertTrue(st.no_provenance)
        self.assertEqual(st.sessions, [])
        rc = w.receipt("E1")
        self.assertFalse(rc["eligibility"]["eligible"])


# ── windows, the alignment, held values, eligibility (12.2.7) ──────────────


class TestScoredWindows(Base):
    def test_sustained_inflation_is_ineligible(self):
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                legacy={"tamper": inflate(1.05, 600, 1000)})],
                 gun=200, finish=1400, pki=pki)
        rc = w.receipt("E1")
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertTrue(rc["eligibility"]["energy"])
        self.assertIn(srv.V_MISMATCH, verdicts(rc))
        self.assertEqual(w.entrant("E1").budget.used, 0)

    def test_a_short_burst_is_effort_not_verified(self):
        pki = sim.make_pki()

        def power(t):
            return 800 if 700 <= t < 715 else 250
        w = race([sim.RiderSpec("E1", identity=pki.device(), power=power,
                                legacy={"tamper": inflate(1.1, 700, 715)})],
                 gun=200, finish=1400, pki=pki)
        rc = w.receipt("E1")
        short = [x for x in rc["windows"] if x["verdict"] == srv.V_MISMATCH]
        self.assertTrue(short)
        for x in short:
            self.assertEqual(x["consequence"], srv.V_EFFORT)
        self.assertEqual(rc["eligibility"]["energy"], [])
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])

    def test_scored_below_verified_is_under_scored(self):
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                legacy={"tamper": inflate(0.8, 0, 9999)})],
                 gun=200, finish=900, pki=pki)
        rc = w.receipt("E1")
        self.assertIn(srv.V_UNDER, verdicts(rc))
        self.assertNotIn(srv.V_MISMATCH, verdicts(rc))
        self.assertEqual(rc["eligibility"]["energy"], [])

    def test_an_honest_hold_across_a_step_is_held_value_over_credit(self):
        pki = sim.make_pki()

        def power(t):
            return 800 if t < 700 else 250
        w = race([sim.RiderSpec("E1", identity=pki.device(), power=power,
                                legacy={"tamper": legacy_drop(699.9, 701.9)})],
                 gun=200, finish=1300, pki=pki)
        rc = w.receipt("E1")
        held = [x for x in rc["windows"] if x["verdict"] == srv.V_HELD]
        self.assertTrue(held, verdicts(rc))
        for x in held:
            self.assertEqual(x["consequence"], srv.V_EFFORT)
            self.assertGreater(x["held"]["seconds"], 1.0)
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])

    def test_one_alignment_a_shifted_stream_is_a_mismatch(self):
        """At T = 2 s, power alternating every 8 s; the scored stream 4 s
        late, far outside the mapping interval: no offset clears every
        window."""
        def power(t):
            return 400 if int(t // 8) % 2 else 100
        policy = srv.RacePolicy(default_t_code=0)
        ok = race([sim.RiderSpec("E1", power=power)], gun=200, finish=600,
                  policy=policy)
        self.assertNotIn(srv.V_MISMATCH, verdicts(ok.receipt("E1")))
        late = race([sim.RiderSpec("E1", power=power,
                                   legacy={"delay_s": 4.0})],
                    gun=200, finish=600, policy=policy)
        rc = late.receipt("E1")
        self.assertTrue(rc["mismatch_at"])
        self.assertIn(srv.V_MISMATCH, verdicts(rc))

    def test_a_rider_made_gap_is_resolution_not_met(self):
        w = race([sim.RiderSpec("E1", up={"tamper": dropper(
            lambda p, t: 600 <= t < 690 and p[0] == pv.PAGE_SESSION and
            not p[1] & 0x80)})], gun=200, finish=1000)
        rc = w.receipt("E1")
        gaps = [x for x in rc["windows"] if "gap" in x.get("cause", [])]
        self.assertTrue(gaps)
        self.assertEqual(w.entrant("E1").budget.used, 0)

    def test_boundary_intervals_and_the_power_curve(self):
        def power(t):
            return 800 if 500 <= t < 515 else 250
        w = race([sim.RiderSpec("E1", power=power)], gun=200, finish=1000)
        rc = w.receipt("E1")
        b = rc["boundaries"]
        self.assertEqual(sorted(x["line"] for x in b), ["finish", "start"])
        for x in b:
            self.assertLessEqual(x["far_max_j"], x["energy_j"])
            self.assertEqual(x["verdict"], srv.V_VERIFIED)
        self.assertEqual(rc["finish"]["bounded_by"], "final")
        lo, hi = rc["power_curve"]["curve"]["60"]
        self.assertLessEqual(lo, hi)
        self.assertGreater(hi, 300)


# ── coverage and the ready state (12.2.6) ──────────────────────────────────


class TestCoverageReady(Base):
    def test_ready_before_the_gun_with_a_tight_bracket(self):
        w = race([sim.RiderSpec("E1")], gun=300, finish=700)
        rc = w.receipt("E1")
        self.assertTrue(rc["ready"]["ready"])
        self.assertTrue(rc["ready"]["before_gun"])
        self.assertLess(rc["ready"]["u_us"], 2 * US)
        self.assertLess(rc["coverage"]["not_covered_s"], 1)

    def test_a_late_start_is_not_ready_at_the_gun_and_not_covered(self):
        policy = srv.RacePolicy(require_verified_start=True)
        w = race([sim.RiderSpec("E1", connect_s=270)], gun=300, finish=900,
                 policy=policy)
        rc = w.receipt("E1")
        self.assertFalse(rc["ready"]["before_gun"])
        self.assertGreater(rc["coverage"]["not_covered_s"], 20)
        self.assertFalse(rc["coverage"]["insufficient"])
        self.assertEqual(rc["eligibility"]["start"],
                         ["verified start required"])

    def test_six_minutes_uncovered_is_coverage_insufficient(self):
        w = race([sim.RiderSpec("E1", connect_s=650)], gun=200, finish=1300)
        rc = w.receipt("E1")
        self.assertTrue(rc["coverage"]["insufficient"])
        self.assertEqual(rc["eligibility"]["coverage"],
                         "not verified: coverage insufficient")


# ── identity, certificates, settings, T (12.2.4, 12.2.9) ───────────────────


class TestIdentity(Base):
    def test_one_device_key_two_entrants_is_flagged(self):
        pki = sim.make_pki()
        d = pv.p256.generate_private_key()
        a = pki.device(device_d=d, serial=1)
        b = pki.device(device_d=d, serial=2, serving=pv.ChannelId(
            0x2346, 0x0B, 5))           # a reissued certificate, same key
        w = race([sim.RiderSpec("E1", identity=a),
                  sim.RiderSpec("E2", identity=b)], gun=200, finish=700,
                 pki=pki)
        for eid in ("E1", "E2"):
            rc = w.receipt(eid)
            self.assertTrue(rc["flags"]["one_key"], eid)
            self.assertFalse(rc["eligibility"]["eligible"])
        w2 = race([sim.RiderSpec("E1", identity=pki.device()),
                   sim.RiderSpec("E2", identity=pki.device(
                       serving=pv.ChannelId(0x2346, 0x0B, 5)))],
                  gun=200, finish=700, pki=pki)
        for eid in ("E1", "E2"):
            self.assertEqual(w2.receipt(eid)["flags"]["one_key"], [])

    def test_a_reissued_certificate_is_fetched_after_a_verify_failure(self):
        pki = sim.make_pki()
        d = pv.p256.generate_private_key()
        old = pki.device(device_d=d, serial=1)
        new = pki.device(device_d=d, serial=2)
        spec = sim.RiderSpec("E1", identity=new, kept_cert=True)
        w = sim.World([spec], seed=3, trust_ctx=pki.context())
        st = w.entrant("E1")
        st.cert = pv.Certificate.decode(old.cert_bytes)
        st.cert_bytes = old.cert_bytes
        w.gun_at(200)
        w.finish_at("E1", 700)
        w.run(800)
        w.finish_feeds()
        self.assertEqual(st.cert_bytes, new.cert_bytes)
        self.assertTrue(any(n[1].startswith("opening statement refused")
                            for n in st.notes))
        self.honest(w, "E1", eligible=True)

    def test_a_kept_certificate_skips_the_fetch(self):
        w = race([sim.RiderSpec("E1", kept_cert=True)], gun=None, run=200,
                 feeds=False)
        st = w.entrant("E1")
        self.assertEqual(st.certs_seen, [])
        self.assertIsNotNone(st.sessions[0].vs.opening)


class TestSettings(Base):
    def test_a_gain_out_of_policy_is_energy_agrees_settings_ineligible(self):
        pki = sim.make_pki()
        policy = srv.RacePolicy(settings=srv.SettingsPolicy(
            gain_range=(9800, 10200)))
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                state=lambda: g1.trainer_state(
                                    left_gain=11000))],
                 gun=200, finish=900, pki=pki, policy=policy)
        rc = w.receipt("E1")
        self.assertEqual(rc["eligibility"]["settings"],
                         ["energy agrees, settings ineligible"])
        self.assertEqual(rc["settings"]["fields"][0]["field"], "left_gain")
        self.assertEqual(rc["settings"]["fields"][0]["value"], 11000)
        self.assertEqual(rc["eligibility"]["energy"], [])
        self.assertNotIn(srv.V_MISMATCH, verdicts(rc))

    def test_R184_settings_out_of_policy_beside_an_energy_reason(self):
        """Found on the bench (2026-12-01, +10 % replay): "energy agrees"
        is not printed beside sustained excess; the settings reason is
        named alone."""
        pki = sim.make_pki()
        policy = srv.RacePolicy(settings=srv.SettingsPolicy(
            gain_range=(9800, 10200)))
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                state=lambda: g1.trainer_state(
                                    left_gain=11000),
                                legacy={"tamper": inflate(1.1, 300, 900)})],
                 gun=200, finish=900, pki=pki, policy=policy)
        rc = w.receipt("E1")
        self.assertTrue(rc["eligibility"]["energy"])
        self.assertEqual(rc["eligibility"]["settings"],
                         ["settings ineligible"])
        self.assertEqual(rc["settings"]["fields"][0]["field"], "left_gain")

    def test_a_change_and_restore_with_notices_lost_is_a_short_span(self):
        """12.2.4: a change and restore between two checkpoints with every
        state notice lost: the epoch no statement reported is "changed or
        unknown settings" from the last checkpoint before it to the first
        affected tick the next statement reports, never to the end."""
        def setup(w):
            r = w.riders["E1"]
            w.at_time(600, lambda: r.device.change(
                r.device_at(), left_gain=10100))
            w.at_time(603, lambda: r.device.change(
                r.device_at(), left_gain=10000))
        w = race([sim.RiderSpec("E1", up={"tamper": dropper(
            lambda p, t: notice_type(p) == pv.NOTICE_STATE)})],
            gun=200, finish=1200, setup=setup)
        rc = w.receipt("E1")
        spans = rc["settings"]["spans"]
        self.assertEqual(len(spans), 1, spans)
        self.assertEqual(spans[0]["verdict"], srv.V_SETTINGS)
        self.assertLess(rc["settings"]["excluded_s"], 60)
        self.assertEqual(rc["eligibility"]["settings"], [])
        self.assertEqual(w.entrant("E1").budget.used, 0)

    def test_a_standing_vouch_bit_is_refused_in_competition(self):
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                state=lambda: g1.trainer_state(vouch=1))],
                 gun=200, finish=700, pki=pki)
        st = w.entrant("E1")
        r = st.sessions[0]
        self.assertIn("standing vouch", r.refused)
        self.assertIsNotNone(r.vs.release_counter)
        self.assertEqual(len([x for x in st.sessions
                              if x.vs.opening is not None]), 1)
        rc = w.receipt("E1")
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertTrue(rc["eligibility"]["settings"])

    def test_set_t_on_request(self):
        def setup(w):
            w.at_time(300, lambda: w.server.request_t("E1", 1))
        w = race([sim.RiderSpec("E1", loss=sim.Loss(seed=3,
                                                    scattered=0.05))],
                 gun=200, finish=900, setup=setup)
        vs = w.sessions("E1")[0]
        self.assertTrue(any(c.t_code == 1 for c in vs.checkpoints))
        self.assertEqual(vs.checkpoints[-1].t_code, 1)
        self.honest(w, "E1")


# ── independence and configuration ─────────────────────────────────────────


class TestIndependence(unittest.TestCase):
    def imports(self, name):
        tree = ast.parse((TOOLS / name).read_text(encoding="utf-8"))
        out = set()
        for n in ast.walk(tree):
            if isinstance(n, ast.Import):
                out |= {a.name for a in n.names}
            elif isinstance(n, ast.ImportFrom) and n.module:
                out.add(n.module)
        return out

    def test_the_server_never_imports_the_scorer_or_the_device_side(self):
        imp = self.imports("ant_race_server.py")
        for bad in ("ant_race_scorer", "ant_provenance_model",
                    "ant_provenance_session", "ant_provenance_rig",
                    "gen_provenance_vectors", "ant_race_sim",
                    "ant_provenance_fixtures"):
            self.assertNotIn(bad, imp)

    def test_the_relay_imports_only_the_codec(self):
        imp = self.imports("ant_race_relay.py")
        self.assertFalse({i for i in imp if i.startswith("ant_provenance")
                          and i != "ant_provenance"})
        self.assertNotIn("ant_race_server", imp)
        self.assertNotIn("ant_race_scorer", imp)

    def test_provisional_values_live_in_the_policy(self):
        p = srv.RacePolicy()
        obj = p.to_obj()
        json.dumps(obj)
        for k in ("settle_s", "eligibility_threshold_s", "tolerance_fraction",
                  "max_gap_s", "boundary_ceiling_w", "detect_fraction"):
            self.assertIn(k, obj)
        self.assertEqual(p.settle_s, 10)
        vec = (TOOLS / "vectors" / "provenance")
        for path in vec.rglob("*"):
            if path.is_file() and path.suffix in (".json", ".md"):
                text = path.read_text(encoding="utf-8")
                for k in ("boundary_ceiling_w", "detect_fraction",
                          "eligibility_threshold_s"):
                    self.assertNotIn(k, text, path)

    def test_verifier_keys_are_never_reused(self):
        def setup(w):
            w.server.request_sessions("E1", 2)
        w = race([sim.RiderSpec("E1")], gun=None, run=300, setup=setup,
                 feeds=False)
        keys = [r.vs.verifier_d for r in w.entrant("E1").sessions]
        self.assertEqual(len(keys), len(set(keys)))
        self.assertEqual(len(keys), len(w.server.used_keys))


# ── fix round 1: the reviewers' reproduced attacks and findings ────────────


def device_swap(w, identity_b, at_s, back_s=None, preload_w=667):
    """The relay answers from a second genuine device (another key, the
    same serving channel ID and boot counter) from `at_s`, back to the
    first at `back_s`. The second device runs from boot, preloaded."""
    import ant_provenance_session as session
    r = w.riders["E1"]
    hooks_a, dev_a = r.hooks, r.device
    hooks_b = session.SessionLayer(session.SessionParams.power())
    dev_b = type(r.device)(identity_b, g1.trainer_state(),
                           update_period=r.period, hooks=hooks_b,
                           transport_factory=session.SessionTransport)
    orig = r.step
    state = {"on": "A"}

    def step():
        at = r.device_at(r.next_T)
        if state["on"] == "A":
            dev_b.update(at, preload_w, r.period)
            dev_b.transmit(at)
        orig()
    r.step = step

    def to_b():
        state["on"] = "B"
        r.device, r.hooks = dev_b, hooks_b
        r.link.q.clear()

    def to_a():
        state["on"] = "A"
        r.device, r.hooks = dev_a, hooks_a
        r.link.q.clear()
    w.at_time(at_s, to_b)
    if back_s is not None:
        w.at_time(back_s, to_a)


class TestFixRound1Placement(Base):
    def test_R92_an_asymmetric_rx_delay_never_ends_verified(self):
        """Security HIGH 1 (probe_a): the relay delays every rx record by
        40 s or 120 s and the scored stream triples in the last seconds.
        The race span is decided on the certain side of each point's
        mapping, and u above the bound is "resolution not met": never
        verified, never eligible."""
        for delay, infl in ((40, (985, 1000)), (120, (950, 1000))):
            with self.subTest(delay=delay):
                pki = sim.make_pki()
                w = race([sim.RiderSpec(
                    "E1", identity=pki.device(), up={"delay_s": delay},
                    legacy={"tamper": inflate(3.0, *infl)})],
                    gun=200, finish=1000, run=1200, pki=pki)
                rc = w.receipt("E1")
                self.assertFalse(rc["origin"]["scored_power_verified"])
                # The judged span reaches the finish: the interval that
                # holds it is judged on its own, never cut out unmarked.
                fin = [bd for bd in rc["boundaries"]
                       if bd["line"] == "finish"]
                self.assertEqual(len(fin), 1)
                # R113: judged at the chain's alignment, which the windows
                # ending at the line narrowed, the straddle can now fail
                # outright; it is never verified.
                self.assertIn(fin[0]["verdict"], (srv.V_RESOLUTION,
                                                  srv.V_MISMATCH))
                rider = w.riders["E1"]
                self.assertGreaterEqual(
                    rider.boot_T / sim.HZ + fin[0]["to_d"] / 64, 1000)
                # R124 (fix round 5): the finish straddle's race side is
                # judged inside every window that meets the line, so the
                # windows ending at the last point carry the inflation and
                # show it as a mismatch; every other window is resolution
                # not met. None is verified.
                self.assertTrue(all(x["verdict"] == srv.V_RESOLUTION or
                                    (x["verdict"] in BAD and
                                     x.get("straddle_excess_j"))
                                    for x in rc["windows"]))
                self.assertTrue([x for x in rc["windows"] if
                                 "placement u" in x.get("cause", [])])

    def test_R101_a_wide_u_never_hides_a_finish_inflation(self):
        """R101: probe_a with a 40 s rx delay and a 7.5 kJ inflation in the
        last 15 s before the finish. The finish straddle's u is above the
        bound, so its race-side scored energy for eligibility is taken at
        the largest feasible offset: ineligible (it was eligible on
        ba871d77, which took the least)."""
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                up={"delay_s": 40},
                                legacy={"tamper": inflate(3.0, 985, 1000)})],
                 gun=200, finish=1000, run=1200, pki=pki)
        rc = w.receipt("E1")
        fin = [bd for bd in rc["boundaries"] if bd["line"] == "finish"][0]
        self.assertEqual(fin["excess_at"], "largest offset (R101)")
        self.assertGreater(fin["excess_j"], 0)
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertTrue(rc["eligibility"]["energy"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R101_honest_u_under_the_bound_stays_eligible(self):
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                loss=sim.Loss(seed=7, scattered=0.06))],
                 gun=200, finish=1000, pki=pki)
        rc = w.receipt("E1")
        for bd in rc["boundaries"]:
            self.assertEqual(bd["excess_at"], "least offset")
            self.assertEqual(bd["excess_j"], 0)
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])
        self.assertTrue(rc["origin"]["scored_power_verified"], verdicts(rc))

    def test_R92_honest_placement_is_within_the_bound(self):
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device())], gun=200,
                 finish=900, pki=pki)
        rc = w.receipt("E1")
        self.assertTrue(rc["origin"]["scored_power_verified"], verdicts(rc))
        self.assertFalse(rc["preliminary"])
        self.assertEqual(rc["alignment_resets"], [])


class TestFixRound1Chains(Base):
    def test_R93_a_device_key_change_is_its_own_chain(self):
        """Security HIGH 2 (probe_b2): A -> B -> A, B preloaded with
        +250 kJ and the scored stream inflated while B answers. Chains join
        only under one key and boot with a consistent tick; the change is
        flagged and ineligible in competition mode; no accumulator is
        unwrapped across keys."""
        pki = sim.make_pki()
        a, b = pki.device(serial=1), pki.device(serial=2)
        w = race([sim.RiderSpec("E1", identity=a,
                                legacy={"tamper": inflate(3.5, 610, 900)})],
                 gun=200, finish=1700, run=1900, pki=pki,
                 setup=lambda w: device_swap(w, b, 600, 1000))
        rc = w.receipt("E1")
        self.assertEqual(len(rc["flags"]["key_change"]), 2)
        self.assertIn("device key changed", rc["eligibility"]["chain"])
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse(rc["origin"]["scored_power_verified"])
        keys = {c["key"] for c in rc["chains"]}
        self.assertEqual(len(keys), 2)
        for iv in rc["intervals"]:
            self.assertLess(iv["energy_j"], 1 << 31, iv)
        for x in rc["windows"]:
            self.assertLess(x["verified_j"], 1 << 31)

    def test_R93_a_swap_in_one_boot_never_merges(self):
        pki = sim.make_pki()
        a, b = pki.device(serial=1), pki.device(serial=2)
        w = race([sim.RiderSpec("E1", identity=a)], gun=200, finish=1500,
                 run=1700, pki=pki,
                 setup=lambda w: device_swap(w, b, 600))
        rc = w.receipt("E1")
        self.assertEqual(len({c["key"] for c in rc["chains"]}), 2)
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse([i for i in rc["intervals"]
                          if "placement" in i.get("cause", "")])

    def test_one_key_check_is_independent_of_receipt_order(self):
        """Conformance HIGH 2 (probe_key): the key usage is recorded as
        pages verify, so the first receipt asked for flags too, in either
        connection order."""
        pki = sim.make_pki()
        d = pv.p256.generate_private_key()
        for first, second in ((60, 1), (1, 60)):
            with self.subTest(e1=first, e2=second):
                a = pki.device(device_d=d, serial=1)
                b = pki.device(device_d=d, serial=2, serving=pv.ChannelId(
                    0x2346, 0x0B, 5))
                w = race([sim.RiderSpec("E1", identity=a, connect_s=first),
                          sim.RiderSpec("E2", identity=b,
                                        connect_s=second)],
                         gun=200, finish=700, pki=pki)
                for eid in ("E1", "E2"):
                    rc = w.receipt(eid)
                    self.assertTrue(rc["flags"]["one_key"], eid)
                    self.assertFalse(rc["eligibility"]["eligible"])


class TestFixRound1Lines(Base):
    def test_R90_intermediate_lines_never_hide_a_sustained_inflation(self):
        """Conformance MEDIUM 3 (probe_bound): case 22 (5 % for 5 min) with
        four intermediate lines inside it stays ineligible; a window that
        contains a line takes nothing from it."""
        pki = sim.make_pki()

        def setup(w):
            w.server.race.lines = [sim.server_us(sim.counts(x))
                                   for x in (650, 720, 790, 860)]
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                legacy={"tamper": inflate(1.05, 600, 900)})],
                 gun=200, finish=1400, pki=pki, setup=setup)
        rc = w.receipt("E1")
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertTrue(rc["eligibility"]["energy"])
        self.assertEqual(len(rc["segments"]), 5)
        for x in rc["windows"]:
            self.assertNotIn("gap_j", x)

    def test_R94_a_long_straddling_interval_at_the_gun(self):
        """Security MEDIUM 3 (probe_c): the relay drops the checkpoints so
        one 64 s interval holds the gun, and the first 20 s are scored at
        x12 (pre-gun 0 W) or x7 (pre-gun honest). Neither is verified or
        eligible: far-side scored energy is not counted, the straddling
        interval is too long to resolve, and race-side scored energy above
        its verified total is a mismatch."""
        def power(t):
            return 600 if 256 <= t < 300 else 250

        def both(*fs):
            def t(line, t_s):
                lines = [line]
                for f in fs:
                    lines = [y for x in lines for y in f(x, t_s)]
                return lines
            return t
        for pre, post in ((0.0, 12.0), (1.0, 7.0)):
            with self.subTest(pre=pre, post=post):
                pki = sim.make_pki()
                drop = dropper(lambda p, t: 262 <= t < 318 and
                               p[0] == pv.PAGE_SESSION and not p[1] & 0x80)
                w = race([sim.RiderSpec(
                    "E1", identity=pki.device(), power=power,
                    up={"tamper": drop},
                    legacy={"tamper": both(inflate(pre, 256, 300),
                                           inflate(post, 300, 320))})],
                    gun=300, finish=1500, run=1650, pki=pki)
                rc = w.receipt("E1")
                self.assertFalse(rc["origin"]["scored_power_verified"])
                self.assertFalse(rc["eligibility"]["eligible"])
                start = [bd for bd in rc["boundaries"]
                         if bd["line"] == "start"]
                self.assertIn(start[0]["verdict"], (srv.V_MISMATCH,
                                                    srv.V_RESOLUTION))

    def test_R94_race_side_energy_above_the_straddle_total_is_a_mismatch(
            self):
        """A short straddling interval: the first seconds after the gun are
        scored above the whole interval's verified energy."""
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                legacy={"tamper": inflate(10.0, 300, 304)})],
                 gun=300, finish=1000, pki=pki)
        rc = w.receipt("E1")
        start = [bd for bd in rc["boundaries"] if bd["line"] == "start"]
        self.assertEqual(start[0]["verdict"], srv.V_MISMATCH, start)
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_boundary_windows_are_reported_apart_and_honest_is_clean(self):
        """Conformance LOW 7: detectable_j holds boundary windows apart;
        an honest ride's boundary windows are not under-scored."""
        w = race([sim.RiderSpec("E1")], gun=200, finish=900)
        rc = w.receipt("E1")
        self.assertIn("windows", rc["detectable_j"])
        self.assertIn("boundary_windows", rc["detectable_j"])
        self.assertTrue(rc["detectable_j"]["boundary_windows"])
        self.assertNotIn(srv.V_UNDER, verdicts(rc))
        for bd in rc["boundaries"]:
            self.assertEqual(bd["verdict"], srv.V_VERIFIED, bd)


class TestFixRound1Receipt(Base):
    def test_R163_under_scored_windows_preserve_spv(self):
        """The receipt keeps the under-score; pending still blocks SPV."""
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                method="accumulated",
                                legacy={"tamper": inflate(
                                    0.8, 400, 500, accumulated=True)})],
                 gun=200, finish=900, pki=pki)
        rc = w.receipt("E1")
        self.assertIn(srv.V_UNDER, verdicts(rc))
        self.assertTrue(rc["eligibility"]["eligible"])
        self.assertTrue(rc["origin"]["scored_power_verified"])
        self.assertGreater(rc["origin"]["under_scored_j"], 0)
        w = race([sim.RiderSpec("E1", identity=pki.device())], gun=200,
                 finish=None, run=600, pki=pki, feeds=False)
        fs = w.entrant("E1").feed
        cut = fs.samples[-1][1] - 30 * US       # the feed lags 30 s behind
        fs.samples = [x for x in fs.samples if x[1] <= cut]
        rc = w.receipt("E1")
        self.assertTrue(rc["preliminary"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R96_decisive_windows_are_judged(self):
        """Conformance MEDIUM 4, security MEDIUM 5: a decisive window that
        requires T = 4 s; with every set T frame dropped by the relay it
        is "resolution not met", delivered it is judged."""
        def is_set_t(line, t_s):
            obj = json.loads(line)
            if obj.get("rec") == "send":
                p = bytes.fromhex(obj["p"])
                if (p[2] >> 4) == pv.OP_SESSION_CTL and \
                        (p[3] >> 5) & 3 == pv.SUBOP_SET_T:
                    return []
            return [line]

        def setup(w):
            w.server.race.decisive = [(sim.server_us(sim.counts(600)),
                                       sim.server_us(sim.counts(700)), 1)]
        for down, want in (({"tamper": is_set_t}, srv.V_RESOLUTION),
                           ({}, None)):
            with self.subTest(dropped=bool(down)):
                w = race([sim.RiderSpec("E1", down=dict(down))], gun=200,
                         finish=900, setup=setup)
                rc = w.receipt("E1")
                self.assertEqual(len(rc["decisive"]), 1)
                d = rc["decisive"][0]
                if want:
                    self.assertEqual(d["verdict"], want)
                    self.assertTrue(any("required T" in c
                                        for c in d["cause"]))
                else:
                    self.assertFalse(any("required T" in c for c in
                                         d.get("cause", [])), d)

    def test_R91_the_close_bounds_the_finish_without_its_final_page(self):
        w = race([sim.RiderSpec("E1", up={"tamper": dropper(
            lambda p, t: is_final(p))})], gun=100, finish=500)
        f = w.receipt("E1")["finish"]
        self.assertEqual(f["finish"], "verified (bounded by close)")
        self.assertEqual(f["final_page"], srv.V_RESOLUTION)
        f = race([sim.RiderSpec("E1")], gun=100,
                 finish=500).receipt("E1")["finish"]
        self.assertEqual((f["finish"], f["final_page"]),
                         ("verified", "verified"))

    def test_low5_the_sustained_test_uses_the_actual_window_length(self):
        """A 16 s window that, across a dropped run of checkpoints, really
        spans more than the threshold is judged on sustained excess."""
        w = race([sim.RiderSpec("E1", up={"tamper": dropper(
            lambda p, t: 400 <= t < 720 and p[0] == pv.PAGE_SESSION and
            not p[1] & 0x80)})], gun=200, finish=1000)
        rc = w.receipt("E1")
        long_short = [x for x in rc["windows"] if x["length"] != "ride" and
                      x["length"] < 300 and x["seconds"] >= 300]
        self.assertTrue(long_short)
        for x in long_short:
            self.assertIn("sustained", x)

    def test_low8_power_curve_upper_bound_takes_the_two_largest_gaps(self):
        j = srv._Judge.__new__(srv._Judge)
        j.p = srv.RacePolicy()
        c = srv.Chain(b"k", 1, b"")
        d, acc = 0, 0
        for step_s, w_ in ((16, 250), (16, 250), (48, 800), (16, 250)):
            c.points.append(srv.Point("cp", 0, 1, d, acc, 0, 0, 3))
            d += step_s * 64
            acc += step_s * w_
        c.points.append(srv.Point("cp", 0, 1, d, acc, 0, 0, 3))
        curve = j.power_curve([c], [{"spans": []}])["curve"]
        lo, hi = curve["60"]
        # The whole 96 s run lies within D + the two largest intervals
        # (60 + 48 + 16 = 124 s); a bound on the run's last interval alone
        # (60 + 2 x 16 = 92 s) would cut it.
        self.assertAlmostEqual(hi, (48 * 800 + 3 * 16 * 250) / 60, 1)
        self.assertLessEqual(lo, hi)


class TestFixRound1Statuses(Base):
    def test_R97_a_forged_status_never_abandons_an_open(self):
        """Security LOW 6: the relay injects SLOTS_FULL statuses for every
        transfer id of OPEN_SESSION while the opening statement comes: the
        open still completes."""
        def setup(w):
            r = w.riders["E1"]
            for t in range(25, 70, 2):
                for tid in range(16):
                    st = pv.StatusFrame(pv.STATUS_SLOTS_FULL,
                                        (pv.OP_OPEN_SESSION << 4) | tid, 0)
                    r.injected_pages.append((sim.counts(t), st.encode()))
            r.injected_pages.sort(key=lambda x: x[0])
        w = race([sim.RiderSpec("E1")], gun=None, run=300, setup=setup,
                 feeds=False)
        st = w.entrant("E1")
        self.assertIsNotNone(st.sessions[0].vs.opening, st.notes)
        self.assertFalse([n for n in st.notes if n[1] == "open abandoned"])

    def test_R97_a_rate_limited_wait_is_capped(self):
        """The first certificate never reaches the server and a forged
        RATE_LIMITED 255 answers every GET_CERT transfer id: the next probe
        waits the policy cap (60 s), not 255 s."""
        def setup(w):
            r = w.riders["E1"]
            for tid in range(16):
                st = pv.StatusFrame(pv.STATUS_RATE_LIMITED,
                                    (pv.OP_GET_CERT << 4) | tid, 255)
                r.injected_pages.append((sim.counts(3), st.encode()))
        drop = dropper(lambda p, t: t < 30 and response(p) is not None and
                       response(p).kind == pv.KIND_CERT)
        w = race([sim.RiderSpec("E1", up={"tamper": drop})], gun=None,
                 run=150, setup=setup, feeds=False)
        st = w.entrant("E1")
        self.assertTrue(st.certs_seen)
        self.assertLess(st.certs_seen[0][0], sim.server_us(sim.counts(120)))

    def test_R98_no_provenance_clears_and_failed_probes_are_not_silence(
            self):
        def setup(w):
            r = w.riders["E1"]
            orig = r.relay.handle_server_line

            def gated(line):
                if w.T < sim.counts(40):
                    rec = pv.parse_record(line)
                    r.relay.server_out(pv.format_record(pv.Sent(
                        rec.id, "acked", 0)))
                    return
                orig(line)
            r.relay.handle_server_line = gated
        w = race([sim.RiderSpec("E1")], gun=None, run=400, setup=setup,
                 feeds=False)
        st = w.entrant("E1")
        self.assertTrue(any(n[1] == "no provenance" for n in st.notes))
        self.assertIsNotNone(st.sessions[0].vs.opening)

        def failing(w):
            r = w.riders["E1"]

            def fail(line):
                rec = pv.parse_record(line)
                r.relay.server_out(pv.format_record(pv.Sent(rec.id, "failed",
                                                            0)))
            r.relay.handle_server_line = fail
        w = race([sim.RiderSpec("E1")], gun=None, run=120, setup=failing,
                 feeds=False)
        self.assertFalse(w.entrant("E1").no_provenance)

    def test_R98_a_new_hello_clears_no_provenance(self):
        w = sim.World([sim.RiderSpec("E1")], seed=1)
        st = w.entrant("E1")
        st.no_provenance = True
        st.probes = 6
        w.run(5)
        self.assertFalse(st.no_provenance)

    def test_R99_plaintext_only_to_loopback(self):
        import contextlib
        import io
        err = io.StringIO()
        with contextlib.redirect_stderr(err), self.assertRaises(SystemExit):
            relay.main(["--token-file", __file__, "--server", "192.0.2.1:1",
                        "--insecure-plaintext", "--chan", "0x0B:9029"])
        self.assertIn("loopback", err.getvalue())
        self.assertTrue(relay.is_loopback("127.0.0.1:47100"))
        self.assertTrue(relay.is_loopback("[::1]:47100"))
        self.assertTrue(relay.is_loopback("localhost:1"))
        self.assertFalse(relay.is_loopback("race.example:1"))


class TestFixRound1Settings(Base):
    def test_low8_every_statement_of_an_epoch_is_checked(self):
        policy = srv.RacePolicy(settings=srv.SettingsPolicy(
            gain_range=(9800, 10200)))
        w = race([sim.RiderSpec("E1")], gun=200, finish=600, policy=policy)
        st = w.entrant("E1")
        key = next(iter(st.statements_by_epoch))
        rows = st.statements_by_epoch[key]
        import dataclasses
        m = rows[0][1]
        bad = dataclasses.replace(m, settings=dataclasses.replace(
            m.settings, left_gain=11000))
        rows.insert(0, (rows[0][0], bad, pv.STATEMENT_PLAIN))
        rc = w.receipt("E1")
        self.assertEqual(rc["settings"]["fields"][0]["value"], 11000)

    def test_low8_calibration_ineligible_costs_eligibility(self):
        pki = sim.make_pki()
        policy = srv.RacePolicy(settings=srv.SettingsPolicy(
            dev_norm_range=(-2, 2)))
        w = race([sim.RiderSpec("E1", identity=pki.device())], gun=200,
                 finish=700, pki=pki, policy=policy)
        rc = w.receipt("E1")
        self.assertEqual(rc["calibration"]["sessions"][0]["eligibility"],
                         "ineligible")
        self.assertIn("calibration ineligible", rc["eligibility"]["settings"])
        self.assertFalse(rc["eligibility"]["eligible"])


class TestFixRound1Revocation(Base):
    def test_low9_revocation_with_no_gun_and_at_a_root_edge(self):
        pki = sim.make_pki(min_sequence=1)
        dev = pki.device()
        fp = pv.key_fingerprint(dev.certificate.public_key)
        ctx = pki.context(revoke=[(pv.REVOKE_FINGERPRINT,
                                   sim.UNIX_AT_ZERO + 400, fp)])
        w = race([sim.RiderSpec("E1", identity=dev)], gun=None, run=700,
                 trust_ctx=ctx)
        rc = w.receipt("E1")
        self.assertIn(srv.V_REVOKED, rc["eligibility"]["chain"])
        self.assertIsNotNone(rc["chains"][0]["revoked_after"])
        self.assertIn(srv.V_REVOKED, [i["verdict"] for i in
                                      rc["intervals"]])
        pki = sim.make_pki(root_not_after=sim.UNIX_AT_ZERO + 500)
        w = race([sim.RiderSpec("E1", identity=pki.device())], gun=200,
                 finish=800, pki=pki)
        rc = w.receipt("E1")
        self.assertIn(srv.V_REVOKED, rc["eligibility"]["chain"])
        ra = rc["chains"][0]["revoked_after"]
        self.assertEqual(ra, sim.server_us(sim.counts(501)))
        self.assertIn(srv.V_REVOKED, verdicts(rc))


class TestFixRound1Policy(unittest.TestCase):
    def test_nit12_timers_are_policy_and_idle_is_normative(self):
        p = srv.RacePolicy()
        for k in ("open_after_close_s", "ctl_repeat_s",
                  "open_timeout_extra_s", "status_wait_cap_s", "reprobe_s",
                  "resolution_u_s", "boundary_resolution_s"):
            self.assertIn(k, p.to_obj())
        self.assertNotIn("idle_s", p.to_obj())
        self.assertEqual(srv.IDLE_S, 300)


# ── fix round 2 (rulings R110-R116) ────────────────────────────────────────


def spike(watts, start_s, end_s):
    """A legacy-hop tamper: the scorer sees `watts` on page 0x10 inside
    [start_s, end_s) (relay time)."""
    def tamper(line, t_s):
        obj = json.loads(line)
        if obj.get("rec") == "page" and start_s <= t_s < end_s:
            p = bytearray.fromhex(obj["p"])
            if p[0] == 0x10:
                p[6], p[7] = watts & 0xFF, watts >> 8
                obj["p"] = bytes(p).hex()
                return [json.dumps(obj)]
        return [line]
    return tamper


def boundary(rc, line):
    return next(bd for bd in rc["boundaries"] if bd["line"] == line)


def scored_j(w, eid, a_s, b_s):
    """Scored energy the server accepted for `eid` between two simulated
    times (seconds)."""
    tr = srv.ScoredTrace(w.entrant(eid).feed.samples, True)
    return tr.energy(sim.server_us(sim.counts(a_s)),
                     sim.server_us(sim.counts(b_s)))


class TestFixRound2LineOffsets(Base):
    """R113 (security re-check HIGH 1): the straddle took its race-side
    energy at one end of the line-side point's mapping interval while the
    eligibility windows passed at whichever alignment offset worked, so up
    to 2u of scored energy beside the line was judged by neither. A spike
    on the legacy hop just after the last checkpoint before the finish (or
    just before the first one after the gun) through a relay that delays
    every rx record: the straddle and the windows that meet its line are
    now judged at the same offsets, and the ride is ineligible."""

    GUN, FIN = 200, 1000

    def ride(self, pki, up, legacy=None):
        return race([sim.RiderSpec("E1", identity=pki.device(), up=up,
                                   legacy=legacy or {})],
                    gun=self.GUN, finish=self.FIN, run=self.FIN + 200,
                    pki=pki)

    def attack(self, delay, line, dur, watts=30000):
        pki = sim.make_pki()
        up = {"delay_s": delay}
        w0 = self.ride(pki, up)
        rc0 = w0.receipt("E1")
        self.assertTrue(rc0["eligibility"]["eligible"], rc0["eligibility"])
        bd = boundary(rc0, line)
        # The line-side point, in simulated time.
        t = w0.riders["E1"].boot_T / sim.HZ + \
            (bd["to_d"] if line == "start" else bd["from_d"]) / 64.0
        w = self.ride(pki, up, {"tamper": spike(watts, t, t + dur)})
        extra = scored_j(w, "E1", self.GUN, self.FIN) - \
            scored_j(w0, "E1", self.GUN, self.FIN)
        return w.receipt("E1"), extra

    def test_R113_a_spike_beside_the_finish_line_at_u_1_3(self):
        rc, extra = self.attack(2.0, "finish", 1.75)
        self.assertGreater(extra, 50000)              # +52 kJ in 1.75 s
        self.assertFalse(rc["eligibility"]["eligible"], extra)
        self.assertTrue(rc["eligibility"]["energy"])
        self.assertNotEqual(boundary(rc, "finish")["verdict"],
                            srv.V_VERIFIED)
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R113_a_spike_beside_the_finish_line_at_u_0_55(self):
        rc, extra = self.attack(0.5, "finish", 0.5)
        self.assertGreater(extra, 14000)
        self.assertFalse(rc["eligibility"]["eligible"], extra)

    def test_R113_a_spike_beside_the_gun_at_u_1_4(self):
        rc, extra = self.attack(2.0, "start", 1.75)
        self.assertGreater(extra, 50000)
        self.assertFalse(rc["eligibility"]["eligible"], extra)
        self.assertNotEqual(boundary(rc, "start")["verdict"],
                            srv.V_VERIFIED)
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R113_honest_rides_through_a_delaying_relay_stay_eligible(self):
        for delay in (0.5, 1.0, 2.0):
            with self.subTest(delay=delay):
                rc = self.ride(sim.make_pki(),
                               {"delay_s": delay}).receipt("E1")
                self.assertTrue(rc["eligibility"]["eligible"],
                                rc["eligibility"])
                for bd in rc["boundaries"]:
                    self.assertEqual(bd["verdict"], srv.V_VERIFIED, bd)
                    self.assertEqual(bd["offsets"], "chain alignment")
                    self.assertNotIn("_pa", bd)


class TestFixRound2Straddles(Base):
    """R110, R114 (conformance re-check HIGH): the straddles skipped the
    unscored, pending, excluded-settings and late checks a window takes,
    and "scored power verified" did not ask for coverage or bounded
    lines."""

    def test_R110_an_unscored_tail_beside_the_finish_is_unscored(self):
        """probe_unsc: every scored sample after finish - 8 s is deleted on
        an honest ride. Closed feed: the finish straddle's race side is
        unscored, the ride ineligible. Open feed: preliminary. Never
        "scored power verified" (both were on 1efc7bbe)."""
        fin = 1007
        for closed in (True, False):
            with self.subTest(closed=closed):
                pki = sim.make_pki()
                w = race([sim.RiderSpec("E1", identity=pki.device(),
                                        loss=sim.Loss(seed=fin,
                                                      scattered=0.08,
                                                      crossings=True))],
                         seed=fin, gun=203, finish=fin, pki=pki,
                         feeds=False)
                st = w.entrant("E1")
                cut = st.finished - 8 * US
                st.feed.samples = [x for x in st.feed.samples
                                   if x[1] <= cut]
                if closed:
                    w.server.close_feed(st.cfg.feed.name)
                rc = w.receipt("E1")
                self.assertFalse(rc["origin"]["scored_power_verified"])
                if closed:
                    self.assertGreater(rc["eligibility"]["unscored"], 0)
                    self.assertFalse(rc["eligibility"]["eligible"])
                    self.assertIn(srv.V_UNSCORED,
                                  [x["verdict"] for x in rc["windows"] +
                                   rc["boundaries"]])
                else:
                    self.assertTrue(rc["preliminary"])
                    self.assertIn("pending",
                                  rc["origin"]["not_scored_power_verified"])

    def test_R110_a_straddle_over_an_excluded_span_is_not_verified(self):
        """A straddle over an excluded settings span takes the span's
        verdict, as a window does."""
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device())], gun=200,
                 finish=900, pki=pki)
        j = srv._Judge(w.server, w.entrant("E1"), w.server.now)
        c = j.chains()[0]
        sv = j.settings_view(c)
        fin = [bd for bd in j.judge_chain(c, sv, None)["boundaries"]
               if bd["line"] == "finish"][0]
        self.assertEqual(fin["verdict"], srv.V_VERIFIED)
        sv["spans"].append({"from_d": fin["from_d"], "to_d": fin["to_d"],
                            "epochs": [0, 0], "verdict": srv.V_SETTINGS})
        res = j.judge_chain(c, sv, None)
        fin = [bd for bd in res["boundaries"] if bd["line"] == "finish"][0]
        self.assertEqual(fin["verdict"], srv.V_SETTINGS)

    def withheld_tail(self, t_cut, factor):
        """The rider's relay withholds every provenance page from t_cut on
        (no verified point after the finish) while the scored stream is
        scaled from t_cut + 2 s to the finish."""
        pki = sim.make_pki()

        def up_t(line, t):
            return [] if t >= t_cut and rx_page(line) is not None \
                else [line]
        return race([sim.RiderSpec("E1", identity=pki.device(),
                                   up={"tamper": up_t},
                                   legacy={"tamper": inflate(factor,
                                                             t_cut + 2,
                                                             1000)})],
                    gun=200, finish=1000, run=1200, pki=pki).receipt("E1")

    def test_R114_insufficient_coverage_is_not_scored_power_verified(self):
        rc = self.withheld_tail(700, 3.0)
        self.assertTrue(rc["coverage"]["insufficient"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R114_an_unbounded_finish_is_not_scored_power_verified(self):
        """x3 for the last 58 s, which no verified point bounds: under the
        coverage threshold, but the finish is unbounded and race time is
        not covered."""
        rc = self.withheld_tail(940, 3.0)
        self.assertGreater(rc["coverage"]["not_covered_s"], 60)
        self.assertFalse(rc["coverage"]["insufficient"])
        self.assertEqual(rc["finish"]["finish"], "unbounded")
        self.assertFalse(rc["origin"]["scored_power_verified"])
        why = rc["origin"]["not_scored_power_verified"]
        self.assertIn("finish unbounded", why)
        self.assertIn("not covered", why)

    def test_R114_an_uncovered_start_is_not_scored_power_verified(self):
        """The relay connects 30 s after the gun and the scorer sees x3 for
        the first 80 s of the race: no verified point bounds the start."""
        pki = sim.make_pki()
        rc = race([sim.RiderSpec("E1", identity=pki.device(), connect_s=230,
                                 legacy={"tamper": inflate(3.0, 200, 280)})],
                  gun=200, finish=1000, run=1200, pki=pki).receipt("E1")
        self.assertGreater(rc["coverage"]["not_covered_s"], 80)
        self.assertFalse(rc["origin"]["scored_power_verified"])
        self.assertIn("start unbounded",
                      rc["origin"]["not_scored_power_verified"])

    def test_R114_an_honest_ride_is_scored_power_verified(self):
        pki = sim.make_pki()
        rc = race([sim.RiderSpec("E1", identity=pki.device())], gun=200,
                  finish=1000, run=1200, pki=pki).receipt("E1")
        self.assertTrue(rc["origin"]["scored_power_verified"],
                        rc["origin"]["not_scored_power_verified"])
        self.assertEqual(rc["coverage"]["not_covered_s"], 0)


class TestFixRound2Finish(Base):
    def test_R115_an_unbounded_finish_states_the_real_unverified_span(self):
        """The relay withholds every provenance page from 940 s on, finish
        at 1000 s: the unverified span runs from the last point's low
        placement (R115 amended) to the line (about 60 s), not T (16 s),
        and the most
        energy that could hide there scales with it."""
        rc = TestFixRound2Straddles.withheld_tail(self, 940, 1.0)
        f = rc["finish"]
        self.assertEqual(f["finish"], "unbounded")
        self.assertGreaterEqual(f["unverified_s"], 60)
        self.assertLess(f["unverified_s"], 80)
        self.assertAlmostEqual(f["unverified_s"],
                               (f["crossing"] - f["unverified_from"]) / US, 3)
        self.assertAlmostEqual(f["max_hidden_j"], srv.RacePolicy()
                               .boundary_ceiling_w * f["unverified_s"],
                               delta=2)    # unverified_s is rounded to ms


class TestFixRound2KeyUse(Base):
    def test_R111_key_use_is_recorded_in_race_time(self):
        """The span a key served an entrant runs from the gun to the
        entrant's finish, never from the session's opening in the pen."""
        pki = sim.make_pki()
        dev = pki.device()
        w = race([sim.RiderSpec("E1", identity=dev)], gun=200, finish=700,
                 pki=pki)
        st = w.entrant("E1")
        uses = w.server.event.uses[pv.key_fingerprint(
            dev.certificate.public_key)]
        self.assertEqual(len(uses), 1)
        _race, eid, a, b, _session = uses[0]
        self.assertEqual(eid, "E1")
        self.assertEqual(a, w.server.race.gun_us)
        self.assertLessEqual(b, st.finished)
        self.assertLess(st.sessions[0].opened_at, a)

    def test_R111_a_key_used_only_in_the_pen_is_not_flagged(self):
        """One key on two entrants' setups while both are in the pen; E1's
        relay leaves before the gun, so the key serves only E2 in race
        time: no one-key flag (both were flagged on 1efc7bbe)."""
        pki = sim.make_pki()
        d = pv.p256.generate_private_key()
        a = pki.device(device_d=d, serial=1)
        b = pki.device(device_d=d, serial=2, serving=pv.ChannelId(
            0x2346, 0x0B, 5))
        w = race([sim.RiderSpec("E1", identity=a, connect_s=1),
                  sim.RiderSpec("E2", identity=b, connect_s=60)],
                 gun=200, finish=700, pki=pki,
                 setup=lambda w: w.at_time(
                     190, w.riders["E1"].disconnect))
        self.assertIsNotNone(w.entrant("E1").sessions[0].vs.opening)
        for eid in ("E1", "E2"):
            self.assertEqual(w.receipt(eid)["flags"]["one_key"], [], eid)


class TestFixRound2Loopback(unittest.TestCase):
    """R112: the plaintext check never trusts the name "localhost": every
    address a name resolves to must be loopback, and the connected peer is
    checked too."""

    @staticmethod
    def infos(*ips):
        import socket
        return [(socket.AF_INET6 if ":" in ip else socket.AF_INET,
                 socket.SOCK_STREAM, 6, "", (ip, 1)) for ip in ips]

    def test_R112_a_name_is_loopback_only_if_every_address_is(self):
        from unittest import mock
        cases = ((("127.0.0.1", "::1"), True),
                 (("192.0.2.7",), False),
                 (("127.0.0.1", "192.0.2.7"), False),
                 ((), False))
        for ips, want in cases:
            with self.subTest(ips=ips), mock.patch.object(
                    relay.socket, "getaddrinfo",
                    return_value=self.infos(*ips)):
                self.assertEqual(relay.is_loopback("localhost:47100"), want)
        with mock.patch.object(relay.socket, "getaddrinfo",
                               side_effect=OSError("no such name")):
            self.assertFalse(relay.is_loopback("localhost:47100"))
        self.assertTrue(relay.is_loopback("127.0.0.1:47100"))
        self.assertTrue(relay.is_loopback("[::1]:47100"))
        self.assertFalse(relay.is_loopback("192.0.2.1:47100"))

    def test_R112_plaintext_checks_the_connected_peer(self):
        from unittest import mock

        class Sock:
            closed = False

            def __init__(self, peer):
                self.peer = peer

            def getpeername(self):
                return (self.peer, 47100)

            def close(self):
                self.closed = True
        bad = Sock("192.0.2.7")
        with mock.patch.object(relay.socket, "create_connection",
                               return_value=bad):
            with self.assertRaises(ConnectionError):
                relay._connect("localhost:47100", False, None)
        self.assertTrue(bad.closed)
        good = Sock("127.0.0.1")
        with mock.patch.object(relay.socket, "create_connection",
                               return_value=good):
            self.assertIs(relay._connect("localhost:47100", False, None),
                          good)


class TestFixRound2NoProvenance(Base):
    def test_R116_the_receipt_shows_no_provenance(self):
        """The relay acks every probe and the device never answers until
        40 s: the receipt shows "no provenance" while it stands, and not
        once a certificate has come."""
        def setup(w):
            r = w.riders["E1"]
            orig = r.relay.handle_server_line

            def gated(line):
                if w.T < sim.counts(40):
                    rec = pv.parse_record(line)
                    r.relay.server_out(pv.format_record(pv.Sent(
                        rec.id, "acked", 0)))
                    return
                orig(line)
            r.relay.handle_server_line = gated
        w = sim.World([sim.RiderSpec("E1")], seed=1)
        setup(w)
        w.run(35)
        rc = w.receipt("E1")
        self.assertEqual(rc["provenance"]["verdict"], srv.V_NO_PROVENANCE)
        self.assertIsNotNone(rc["provenance"]["at"])
        w.run(200)
        self.assertTrue(w.entrant("E1").certs_seen)
        self.assertIsNone(w.receipt("E1")["provenance"]["verdict"])

    def test_R116_failed_probe_results_are_paced_by_policy(self):
        """A relay that reports every send "failed": the probes are not
        silence (R98), and a round of them waits reprobe_s before the
        next, never one every 2 s (about 55 probes in 120 s on 1efc7bbe)."""
        sends = []

        def setup(w):
            r = w.riders["E1"]

            def fail(line):
                rec = pv.parse_record(line)
                if not sends or sends[-1][1] != rec.p:
                    sends.append((w.T, rec.p))   # a new probe, not a retry
                r.relay.server_out(pv.format_record(pv.Sent(rec.id, "failed",
                                                            0)))
            r.relay.handle_server_line = fail
        w = race([sim.RiderSpec("E1")], gun=None, run=150, setup=setup,
                 feeds=False)
        st = w.entrant("E1")
        self.assertFalse(st.no_provenance)
        p = srv.RacePolicy()
        rounds = 1 + int(150 // p.reprobe_s)
        self.assertLessEqual(len(sends), rounds * p.probe_count,
                             [t for t, _ in sends])
        self.assertGreaterEqual(len(sends), p.probe_count)
        # Between rounds: at least reprobe_s - one probe gap of quiet.
        gaps = [b[0] - a[0] for a, b in zip(sends, sends[1:])]
        self.assertGreaterEqual(max(gaps),
                                sim.counts(p.reprobe_s - p.probe_gap_s))
        self.assertIsNone(w.receipt("E1")["provenance"]["verdict"])


class TestFixRound2Hygiene(unittest.TestCase):
    def test_consistent_unwraps_the_later_session_onto_the_chain(self):
        """The chain's last point is unwrapped past 2^32; the next
        session's opening carries its raw accumulator. The energy test
        compares them after unwrapping, so a jump far above the
        reconstruction bound is caught (it compared a negative difference
        on 1efc7bbe and joined)."""
        j = srv._Judge.__new__(srv._Judge)
        j.p = srv.RacePolicy()
        u32 = 1 << 32
        last = srv.Point("cp", 0, 1, 0, u32 + 100, 0, 0, 3, 0, 0)
        d = 16 * 64
        for gained, want in ((16 * 250, ""),
                             (10 ** 6, "energy above the reconstruction "
                                       "bound")):
            with self.subTest(gained=gained):
                first = srv.Point("open", 1, 1, d, 100 + gained, 0, 0, None,
                                  0, 0)
                self.assertEqual(j.consistent(last, first,
                                              pv.CLASS_TRAINER), want)


# ── fix round 3 (rulings R115 amended, R117, R121) ─────────────────────────


def steps_ride(pki, **kw):
    """An honest ride stepping between 150 and 400 W every 10 s through a
    relay with a 20 ms rx delay."""
    return race([sim.RiderSpec("E1", identity=pki.device(),
                               up={"delay_s": 0.02},
                               power=lambda t: 400 if int(t // 10) % 2
                               else 150)],
                gun=200, finish=1000, run=1200, pki=pki, **kw)


class TestFixRound3Timing(Base):
    def test_R117_timing_outside_a_decisive_window_is_informational(self):
        """The honest 10 s step ride at 20 ms: its 16 s windows fall short
        of the detect fraction only on timing. They are reported and the
        ride is "scored power verified" (15 windows "resolution not met"
        and no SPV on 1ad51534)."""
        rc = steps_ride(sim.make_pki()).receipt("E1")
        info = [x for x in rc["windows"] if x.get("timing")]
        self.assertTrue(info)
        for x in info:
            self.assertEqual(x["timing"], srv.V_TIMING_INFO)
            self.assertEqual(x["verdict"], srv.V_VERIFIED, x)
        self.assertNotIn(srv.V_RESOLUTION, verdicts(rc))
        self.assertTrue(rc["eligibility"]["eligible"])
        self.assertTrue(rc["origin"]["scored_power_verified"],
                        rc["origin"]["not_scored_power_verified"])

    def test_R117_a_decisive_window_that_fails_timing_blocks_spv(self):
        """The same ride with one of those 16 s stretches marked decisive
        (judged in the receipt, no required T): "resolution not met"
        (timing) there, and no SPV. A decisive span is judged at the
        chain's final alignment (R120), narrower than a sliding window's,
        so the honest ride's decisive window clears 10 %; the policy here
        asks for 8 %."""
        w = steps_ride(sim.make_pki(),
                       policy=srv.RacePolicy(detect_fraction=0.08))
        rc = w.receipt("E1")
        self.assertTrue(rc["origin"]["scored_power_verified"],
                        rc["origin"]["not_scored_power_verified"])
        st = w.entrant("E1")
        j = srv._Judge(w.server, st, w.server.now)
        pts = {q.d: q for q in j.chains()[0].points}
        hit = None
        for x in [x for x in rc["windows"] if x.get("timing") and
                  x["length"] == 16]:
            w.server.race.decisive = [(pts[x["from_d"]].place("lo"),
                                       pts[x["to_d"]].place("hi"), None)]
            rc2 = judged(w, "E1")
            d = rc2["decisive"][0]
            if d["verdict"] == srv.V_RESOLUTION and \
                    "timing" in d.get("cause", []):
                hit = rc2
                break
        self.assertIsNotNone(hit, "no decisive window failed on timing")
        self.assertFalse(hit["origin"]["scored_power_verified"])
        self.assertTrue(hit["eligibility"]["eligible"])


class TestFixRound3Finish(Base):
    def test_R115_amended_the_unbounded_span_runs_from_the_low_placement(
            self):
        """Fail closed: from the last point not certainly after the line,
        at its LOW placement (it ran from the high placement on
        1ad51534)."""
        pki = sim.make_pki()

        def up_t(line, t):
            return [] if t >= 940 and rx_page(line) is not None else [line]
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                up={"tamper": up_t})],
                 gun=200, finish=1000, run=1200, pki=pki)
        f = w.receipt("E1")["finish"]
        self.assertEqual(f["finish"], "unbounded")
        j = srv._Judge(w.server, w.entrant("E1"), w.server.now)
        q = max((q for c in j.chains() for q in c.points
                 if q.place("lo") < f["crossing"]),
                key=lambda q: q.place("lo"))
        self.assertLess(q.place("lo"), q.place("hi"))
        self.assertEqual(f["unverified_from"], q.place("lo"))
        self.assertAlmostEqual(f["unverified_s"],
                               (f["crossing"] - q.place("lo")) / US, 3)


class TestFixRound3KeyUse(Base):
    def test_R121_with_no_gun_the_whole_ride_counts(self):
        """One key on two entrants with no gun and no finish: the span is
        the whole ride, so the overlap is flagged (nothing was recorded on
        1ad51534)."""
        pki = sim.make_pki()
        d = pv.p256.generate_private_key()
        a = pki.device(device_d=d, serial=1)
        b = pki.device(device_d=d, serial=2, serving=pv.ChannelId(
            0x2346, 0x0B, 5))
        w = race([sim.RiderSpec("E1", identity=a),
                  sim.RiderSpec("E2", identity=b, connect_s=30)],
                 gun=None, finish=None, run=400, pki=pki, feeds=False)
        for eid in ("E1", "E2"):
            self.assertTrue(w.receipt(eid)["flags"]["one_key"], eid)
        uses = w.server.event.uses[pv.key_fingerprint(
            a.certificate.public_key)]
        r = w.entrant("E1").sessions[0]
        row = next(u for u in uses if u[1] == "E1")
        self.assertEqual(row[2], r.opened_at)
        self.assertEqual(row[3], max(r.opened_at,
                                     r.vs.checkpoints[-1].arrival))


# ── fix round 4 (rulings R120 amended, R123) ───────────────────────────────


class TestFixRound4StartStraddleAlignment(Base):
    """Security re-check of round 3 (HIGH): the rider changes a trainer
    setting 1 s after the first checkpoint past the gun (208 s). The server
    fetches a statement whose point lands less than T later, so no window
    ends there and the gun straddle was judged over that point's whole
    mapping interval (relay delay 2 s, u about 1.4 s). It passed at the low
    offsets that the windows from 208 s later reject. The straddle is now
    judged at the offsets surviving every window that starts at the first
    race point (R120 amended)."""

    GUN, FIN = 200, 1000

    def attack(self, watts, change=True):
        pki = sim.make_pki()

        def setup(w):
            if change:
                r = w.riders["E1"]
                w.at_time(209, lambda: r.device.change(r.device_at(),
                                                       left_gain=10100))
        return race([sim.RiderSpec("E1", identity=pki.device(),
                                   up={"delay_s": 2.0},
                                   legacy={"tamper": spike(watts, 208.0,
                                                           209.75)})],
                    gun=self.GUN, finish=self.FIN, pki=pki,
                    run=self.FIN + 200, setup=setup).receipt("E1")

    def test_control_without_the_change_is_a_mismatch(self):
        rc = self.attack(2100, change=False)
        self.assertEqual(boundary(rc, "start")["verdict"], srv.V_MISMATCH)
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R120_a_settings_change_buys_no_spv_eligible_spike(self):
        rc = self.attack(2100)                         # +3.2 kJ in 1.75 s
        self.assertEqual(boundary(rc, "start")["verdict"], srv.V_MISMATCH)
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R120_a_settings_change_buys_no_spv_large_spike(self):
        rc = self.attack(30000)                        # +52 kJ in 1.75 s
        self.assertEqual(boundary(rc, "start")["verdict"], srv.V_MISMATCH)
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse(rc["origin"]["scored_power_verified"])


class TestFixRound4Eligibility(Base):
    def test_R123_an_ineligible_ride_never_claims_spv(self):
        """An honest, fully verified ride under a policy that requires a
        verified start, where the entrant became ready only after the gun:
        ineligible on that ground alone, so no SPV (claimed on 07b4cec5)."""
        from unittest import mock
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device())], gun=200,
                 finish=1000, run=1200, pki=pki,
                 policy=srv.RacePolicy(require_verified_start=True))
        rc = w.receipt("E1")
        self.assertTrue(rc["origin"]["scored_power_verified"])
        late = {"ready": True, "at": w.server.race.gun_us + US, "u_us": 0,
                "before_gun": False}
        with mock.patch.object(srv._Judge, "ready", return_value=late):
            rc = judged(w, "E1")
        self.assertEqual(rc["eligibility"]["start"],
                         ["verified start required"])
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertTrue(all(x["verdict"] == srv.V_VERIFIED
                            for x in rc["windows"] + rc["boundaries"]))
        self.assertFalse(rc["origin"]["scored_power_verified"])
        self.assertIn("not eligible",
                      rc["origin"]["not_scored_power_verified"])


# ── fix round 5 (ruling R124) ──────────────────────────────────────────────


def settings_changes(times):
    """A setup changing a trainer setting (left gain, in policy) at each
    of `times` (simulated seconds), alternating two values."""
    def setup(w):
        r = w.riders["E1"]
        for n, t in enumerate(times):
            w.at_time(t, lambda n=n: r.device.change(
                r.device_at(), left_gain=10100 if n % 2 == 0 else 10000))
    return setup


class TestFixRound5StatementAsFirstRacePoint(Base):
    """Round-4 security re-check (HIGH, R124): an honest-latency relay. The
    rider changes a trainer setting 1 s before the gun, so the fetched
    statement (tick 202 s) is the first point certainly inside the race and
    the next point is the grid checkpoint at 208 s. Windows started only
    at "the latest point at least L before" each end point, and no point
    ever falls in [202+L, 208+L) on the 16 s grid, so the 6 s from 202 s
    to 208 s was judged by the RIDE window alone, whose allowance grows
    with the whole race. Windows are now anchored at every point, starting
    and ending there. Without the change, the same spike is a gun straddle
    mismatch and, in the 1 h race, a 300 s sustained excess."""

    GUN = 200

    def attack(self, watts, fin, change=True):
        pki = sim.make_pki()
        legacy = {} if watts is None else {"tamper": spike(watts, 202.5,
                                                           207.5)}
        return race([sim.RiderSpec("E1", identity=pki.device(),
                                   legacy=legacy)],
                    gun=self.GUN, finish=fin, pki=pki, run=fin + 200,
                    setup=settings_changes([199] if change else []))

    def test_control_without_the_change(self):
        rc = self.attack(3000, 3800, change=False).receipt("E1")
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R124_800s_race_4kJ_in_5s_is_not_spv(self):
        rc = self.attack(1000, 1000).receipt("E1")      # +4.1 kJ
        self.assertFalse(rc["origin"]["scored_power_verified"])
        self.assertTrue(rc["window_coverage"]["holds"])

    def test_R124_1h_race_15kJ_in_5s_is_ineligible(self):
        rc = self.attack(3000, 3800).receipt("E1")      # +15.1 kJ
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R124_a_window_of_every_length_starts_at_the_statement(self):
        w = self.attack(None, 1000)                     # honest power
        rc = w.receipt("E1")
        j = srv._Judge(w.server, w.entrant("E1"), w.now)
        pts = j.chains()[0].points
        first = pts[j.first_after(pts, w.server.race.gun_us)]
        self.assertEqual(first.kind, "stmt")
        starts = {x["length"] for x in rc["windows"]
                  if x["from_d"] == first.d}
        self.assertLessEqual({16, 32, 64, 300}, starts)
        self.assertTrue(rc["eligibility"]["eligible"])
        self.assertTrue(rc["origin"]["scored_power_verified"],
                        rc["origin"]["not_scored_power_verified"])


def bare_judge(policy=None):
    """A judge with only a policy: enough for the window plan."""
    j = srv._Judge.__new__(srv._Judge)
    j.p = policy or srv.RacePolicy()
    return j


def plain_points(seconds):
    return [srv.Point("cp", 0, 0, round(s * 64), 0, 0, 0, None)
            for s in seconds]


class TestPass2WindowRules(unittest.TestCase):
    @staticmethod
    def line_server(default_t_code=2, decisive=()):
        s = srv.RaceServer.__new__(srv.RaceServer)
        s.p = srv.RacePolicy(default_t_code=default_t_code)
        s.race = srv.RaceConfig("scheduled", scheduled_gun_us=100 * US,
                                expected_finish_us={"E1": 500 * US},
                                decisive=list(decisive))
        return s

    @staticmethod
    def line_entrant(devtype=0x0B, sessions=1, want=1):
        rs = [SimpleNamespace(live=True, line_t_target=None, want_t=None,
                              t_window=None, t_refused={}, requested_t=3,
                              vs=SimpleNamespace(state="active", b=0,
                                                 t_at=lambda b: 3))
              for _ in range(sessions)]
        st = SimpleNamespace(cfg=SimpleNamespace(
            id="E1", channel=pv.Channel(1, devtype, 5)), sessions=rs,
            want_sessions=want, finished=None, rx_at=0)
        return st, rs

    def test_line_schedule_keeps_decisive_t_and_restores_the_race_default(self):
        s = self.line_server(decisive=[(65 * US, 160 * US, 0)])
        st, (r,) = self.line_entrant()
        for seconds, expected in ((59, None), (60, 0), (139, 0),
                                  (140, 0), (160, 2), (459, 2), (460, 1),
                                  (499, 1), (500, 1)):
            with self.subTest(seconds=seconds):
                st.rx_at = seconds * US
                s._line_schedule(st, seconds * US)
                self.assertEqual(r.want_t, expected)
        # R169 (L4): the finish window lasts until the finish is recorded.
        st.finished = 530 * US
        s._line_schedule(st, 531 * US)
        self.assertEqual(r.want_t, 2)
        s.p = srv.RacePolicy(default_t_code=0)
        self.assertFalse(s._line_dense(st, 60 * US))
        self.assertFalse(s._line_dense(st, 460 * US))

    def test_R169_line_t_is_the_finest_the_device_budget_admits(self):
        s = self.line_server(default_t_code=3)
        for devtype, sessions, want, code in (
                (0x11, 1, 1, 1),        # FE-C, one slot: T = 4 s
                (0x11, 1, 2, 2),        # FE-C, a second slot wanted: 8 s
                (0x11, 2, 2, 2),        # FE-C, two slots: 8 s
                (0x0B, 2, 2, 1)):       # Bicycle Power, two slots: 4 s
            with self.subTest(devtype=devtype, sessions=sessions):
                st, rs = self.line_entrant(devtype, sessions, want)
                self.assertEqual(s._line_code(st), code)
                st.rx_at = 70 * US
                s._line_schedule(st, 70 * US)
                self.assertEqual({r.want_t for r in rs}, {code})

    def test_ble_carriage_admits_one_second_floor(self):
        s = self.line_server(default_t_code=0)
        st, _ = self.line_entrant(0x11)
        st.cfg.provenance_carriage = "ble"
        self.assertEqual(s._line_code(st), 0)

    def test_R169_a_refused_line_t_is_never_requested_again_there(self):
        s = self.line_server(default_t_code=3)
        st, (r,) = self.line_entrant(0x11)
        st.rx_at = 70 * US
        s._line_schedule(st, 70 * US)
        self.assertEqual(r.want_t, 1)
        r.t_refused[("gun",)] = {1}
        s._line_schedule(st, 72 * US)
        self.assertEqual(r.want_t, 2)       # the next coarser, once
        r.t_refused[("gun",)] = {1, 2}
        r.want_t = None
        s._line_schedule(st, 74 * US)
        self.assertEqual(r.want_t, 3)       # back to the race's own T
        # A new window starts afresh.
        st.rx_at = 470 * US
        s._line_schedule(st, 470 * US)
        self.assertEqual(r.want_t, 1)

    def test_F5_a_line_window_opening_into_a_relay_silence_waits(self):
        s = self.line_server(default_t_code=3)
        st, (r,) = self.line_entrant(0x11)
        st.rx_at = 20 * US                  # silent for 50 s at T = 16 s
        s._line_schedule(st, 70 * US)
        self.assertIsNone(r.want_t)
        self.assertIsNone(r.line_t_target)
        st.rx_at = 71 * US                  # heard again: densified
        s._line_schedule(st, 72 * US)
        self.assertEqual(r.want_t, 1)
        st.rx_at = 0                        # a later silence changes nothing
        r.want_t = None
        s._line_schedule(st, 100 * US)
        self.assertIsNone(r.want_t)
        self.assertEqual(r.line_t_target, 1)

    def test_H1_densifying_waits_while_another_slot_is_opening(self):
        s = self.line_server(default_t_code=3)
        st, (r, other) = self.line_entrant(0x11, sessions=2, want=2)
        other.vs = SimpleNamespace(state="opening")
        st.rx_at = 70 * US
        s._line_schedule(st, 70 * US)
        self.assertIsNone(r.want_t)
        other.vs = SimpleNamespace(state="active", b=0, t_at=lambda b: 3)
        s._line_schedule(st, 71 * US)
        self.assertEqual((r.want_t, other.want_t), (2, 2))

    def test_event_power_includes_one_interval_on_each_side(self):
        j = bare_judge()
        ctx = {"pts": plain_points(range(6)), "power": [990, 600, 0, 700, 910],
               "finish_iv": range(0)}
        self.assertEqual(j.p_event(ctx, 2, 3), 700)

    def test_R167c_the_finish_interval_never_raises_event_power(self):
        """The interval holding the finish line (effort beyond the line)
        is not a neighbour for R162; a window's own intervals still
        count. The gun's interval may raise it (R167 (c))."""
        j = bare_judge()
        ctx = {"pts": plain_points(range(6)), "power": [990, 600, 0, 700, 910],
               "finish_iv": range(3, 4)}
        self.assertEqual(j.p_event(ctx, 2, 3), 600)     # 700 not taken
        ctx["finish_iv"] = range(0, 1)
        self.assertEqual(j.p_event(ctx, 1, 2), 600)     # 990 not taken
        ctx["finish_iv"] = range(0)
        self.assertEqual(j.p_event(ctx, 1, 2), 990)

    def test_a_held_window_keeps_only_offsets_that_explain_the_overcredit(self):
        j = bare_judge()
        points = [dataclasses.replace(q, acc=2_000 * n, lo=0, hi=0)
                  for n, q in enumerate(plain_points((0, 10)))]
        channel = pv.Channel(1, 0x0B, 5)
        trace = [(0, 9 * US, 200, True, channel),
                 (9 * US, 10 * US, 350, False, channel),
                 (10 * US, 11 * US, 580, True, channel)]
        j.trace = srv.ScoredTrace(trace, closed=True)
        j.late = lambda q: False
        j.source_check = lambda chs: "reported source matches"
        ctx = {"pts": points, "offs": [0, 64], "power": [200], "excl": [],
               "revoked_after": None, "crank": True, "hold_excess": {}}
        held = j._judge_span(ctx, points, 0, 1, 2_000, 200, 50, None, None)
        self.assertEqual(held["verdict"], srv.V_HELD)
        self.assertEqual(held["_pass"], set())
        self.assertEqual(held["_hold_pass"], {0})
        self.assertEqual(held["_hold_forgiven"], 100)

        ctx["crank"] = False
        trainer = j._judge_span(ctx, points, 0, 1, 2_000, 200, 50, None, None)
        self.assertEqual(trainer["verdict"], srv.V_HELD)
        self.assertEqual(trainer["_pass"], set())
        self.assertNotIn("_hold_forgiven", trainer)

        ctx["crank"] = True
        j.trace = srv.ScoredTrace([(0, 9 * US, 217, True, channel)] + trace[1:],
                                  closed=True)
        unsupported = j._judge_span(ctx, points, 0, 1, 2_000, 200, 50,
                                    None, None)
        self.assertEqual(unsupported["verdict"], srv.V_HELD)
        self.assertEqual(unsupported["_pass"], set())

    def test_under_score_totals_skip_nested_double_counting(self):
        j = bare_judge()
        rows = [{"from_d": a, "to_d": b, "hold": e}
                for a, b, e in ((0, 4, 200), (0, 8, 150), (4, 8, 300),
                                (1, 7, 480), (8, 10, 100))]
        self.assertEqual(j.disjoint_energy(rows, "hold"), 600)

    def test_R170_hold_charge_is_disjoint_windows_of_any_length(self):
        """R170 as amended by R173 (b): the over-credit beyond each
        window's allowance, summed over forgiven windows of any length that
        are disjoint in device time. Nested windows are not added on top
        (no device time twice), but a hold over the allowance only at
        another length elsewhere is charged too; a held row not forgiven
        is free."""
        j = bare_judge()

        def row(a, b, length, over, forgiven=True):
            out = {"verdict": srv.V_HELD, "from_d": a, "to_d": b,
                   "length": length, "over_allowance_j": over}
            if forgiven:
                out["_hold_forgiven"] = over + 50
            return out
        rows = [row(0, 4, 16, 300), row(4, 8, 16, 200), row(2, 6, 16, 450),
                row(0, 8, 32, 400), row(8, 16, 32, 100, forgiven=False),
                row(16, 24, 32, 250), row(16, 32, 64, 180),
                {"verdict": srv.V_VERIFIED, "from_d": 0, "to_d": 9,
                 "length": 64}]
        # 300 + 200 (16) and 250 (32, elsewhere); the 32 and 64 windows
        # over the same device time are not added.
        self.assertEqual(j.hold_charge(rows), 750)

    def test_required_t_blocks_spv_for_a_held_decisive_window(self):
        j = bare_judge()
        j.s = SimpleNamespace(race=SimpleNamespace(decisive=[(0, 10 * US, 1)]))
        j.span_between = lambda *args: {
            "verdict": srv.V_HELD, "_hold_forgiven": 100, "_t_span": (0, 2)}
        ctx = {"offs": [0]}
        points = [dataclasses.replace(q, t_code=3)
                  for q in plain_points((0, 5, 10))]
        bad = j.decisive(ctx, points)[0]
        self.assertEqual(bad["verdict"], srv.V_HELD)
        self.assertNotIn("_hold_forgiven", bad)
        self.assertEqual(bad["cause"], ["required T not in effect ([3])"])

        points = [dataclasses.replace(q, t_code=1) for q in points]
        shown = j.decisive(ctx, points)[0]
        self.assertEqual(shown["_hold_forgiven"], 100)

    def test_long_gap_time_excludes_only_the_mid_race_union(self):
        j = bare_judge()
        chains = [SimpleNamespace(points=[
            dataclasses.replace(q, lo=0, hi=0) for q in plain_points((a, b))])
            for a, b in ((0, 80), (80, 144), (144, 224), (160, 240), (240, 310))]
        gaps = j.long_gap_spans(chains, 10 * US, 300 * US)
        self.assertEqual(j.excluded_seconds(gaps), 96)
        self.assertEqual(j.excluded_seconds(gaps + [(220 * US, 290 * US)]),
                         146)
        p, q = plain_points((100, 400))
        shifted = SimpleNamespace(points=[dataclasses.replace(p, lo=0, hi=0),
            dataclasses.replace(q, lo=-1, hi=-1)])
        self.assertEqual(j.excluded_seconds(
            j.long_gap_spans([shifted], 0, 500 * US)), 300)


class TestPass2ScoringMethod(Base):
    """R171: the scoring method is bound to the authenticated class (R160:
    a trainer accumulated, a power meter instantaneous); a feed scored
    otherwise is never scored power verified."""

    def test_R171_a_trainer_scored_instantaneous_is_not_spv(self):
        pki = sim.make_pki()
        for method, ok in (("accumulated", True), ("instantaneous", False)):
            with self.subTest(method=method):
                w = race([sim.RiderSpec("E1", identity=pki.device(),
                                        method=method)],
                         gun=200, finish=700, pki=pki)
                rc = w.receipt("E1")
                self.assertTrue(rc["eligibility"]["eligible"])
                self.assertEqual(rc["origin"]["method"], method)
                self.assertEqual(rc["origin"]["scored_power_verified"], ok)
                why = rc["origin"]["not_scored_power_verified"]
                self.assertEqual(any("scoring method" in x for x in why),
                                 not ok, why)

    def test_R171_a_class_3_device_fails_closed_without_a_crash(self):
        """p65 (b), (c): a class 3 (time and distance) certificate and
        statements. The world builds (the scorer has no power method for
        class 3, so it scores as before R160) and the receipt refuses SPV
        for the method, never raising."""
        for classes in ((1, 2), (1, 2, 3)):
            with self.subTest(classes=classes):
                pki = sim.make_pki(classes=classes)

                def state():
                    return g1.trainer_state(
                        cls=pv.CLASS_TREADMILL, source=9,
                        dev_norm=pv.DEV_NORM_UNAVAILABLE,
                        dev_norm_threshold=0)
                w = race([sim.RiderSpec(
                    "E1", identity=pki.device(equipment=pv.CLASS_TREADMILL),
                    state=state)], gun=200, finish=700, pki=pki, run=900)
                rc = w.receipt("E1")
                self.assertFalse(rc["origin"]["scored_power_verified"])
                if 3 in classes:
                    self.assertTrue(any(
                        "scoring method" in x for x in
                        rc["origin"]["not_scored_power_verified"]))

    def test_R171_the_scorer_refuses_a_class_with_no_power_method(self):
        import ant_race_scorer as scorer
        with self.assertRaises(ValueError):
            scorer.ScorerConfig.for_source(
                scorer.Channel(1, 0x0B, 5), pv.CLASS_TREADMILL, "E1", {})


class TestPass2FinishHorizon(Base):
    """R167 (d): the accumulated method's 20 s horizon never carries
    effort from beyond the finish line into the race. The relay only
    withholds legacy pages from 2 s before the line while the rider
    sprints after it (no page forged): the honest ride stays eligible
    and verified, with nothing moved into the race."""

    def test_R167d_finish_dropout_does_not_back_fill(self):
        gun, fin = 302.0, 1202.0
        for carriage in ("0x0B", "fec"):
            with self.subTest(carriage=carriage):
                import test_ant_race_acceptance as acc
                power = (lambda t: 1200 if fin <= t < fin + 16 else 250)
                spec = acc.rider("A", power=power, carriage=carriage,
                                 legacy={"tamper": legacy_drop(fin - 2,
                                                               fin + 16)})

                def setup(w):
                    if carriage == "fec":
                        acc.make_fec_scheduled(w.riders["A"])
                w = acc.ride([spec], gun=gun, finish=fin, setup=setup,
                             tail=400 if carriage == "fec" else acc.TAIL_S)
                rc = w.receipt("A")
                j = srv._Judge(w.server, w.entrant("A"), w.now)
                moved = j.trace.energy(srv_s(gun), srv_s(fin)) - \
                    250 * (fin - gun)
                self.assertEqual(rc["origin"]["method"], "accumulated")
                self.assertTrue(rc["eligibility"]["eligible"])
                self.assertTrue(rc["origin"]["scored_power_verified"],
                                rc["origin"]["not_scored_power_verified"])
                self.assertLessEqual(moved, 0)


class TestFixRound5WindowPlan(unittest.TestCase):
    """R124 on the plan alone: every interval between consecutive race
    points, for every window length, lies inside a window of that length,
    over random point sets (a 16 s grid at a random phase, statements at
    random ticks, lost checkpoints, a long gap)."""

    def test_R124_every_interval_lies_in_a_window_of_every_length(self):
        rng = random.Random(124)
        j = bare_judge()
        for n in range(200):
            phase = rng.uniform(0, 16)
            grid = [phase + 16 * x for x in range(rng.randrange(3, 90))]
            grid = [t for t in grid if rng.random() > 0.08]
            stmts = [rng.uniform(grid[0], grid[-1]) // 2 * 2
                     for _ in range(rng.randrange(0, 6))]
            if rng.random() < 0.5:
                stmts.append(grid[0] - rng.choice((2, 4, 6, 10)))
            if rng.random() < 0.3 and len(grid) > 8:
                cut = rng.randrange(2, len(grid) - 4)
                grid = grid[:cut] + grid[cut + rng.randrange(1, 10):]
            secs = sorted(set(round(t, 4) for t in grid + stmts))
            pts = plain_points(secs)
            plan, lens, union = j.window_plan(pts)
            judged = [(i, k, c) for k in plan for i, c in plan[k].items()]
            self.assertEqual(j.window_coverage(pts, judged, lens, union,
                                               []), [], (n, secs))
            for i, k, _c in judged:
                self.assertLess(i, k)

    def test_R124_the_end_anchored_windows_alone_left_the_first_gap(self):
        """The round-4 hole on the plan: a statement 6 s before the first
        grid checkpoint. Only the ride window met it before."""
        j = bare_judge()
        pts = plain_points([202] + [208 + 16 * x for x in range(50)])
        plan, lens, union = j.window_plan(pts)
        old = []
        for k in range(1, len(pts)):
            for L in lens[k]:
                cand = [i for i in range(k)
                        if (pts[k].d - pts[i].d) / 64.0 >= L]
                if cand:
                    old.append((cand[-1], k, {L}))
        holes = j.window_coverage(pts, old, lens, union, [])
        self.assertTrue([h for h in holes if h.get("from_d") == pts[0].d])
        judged = [(i, k, c) for k in plan for i, c in plan[k].items()]
        self.assertEqual(j.window_coverage(pts, judged, lens, union, []),
                         [])
        firsts = {L for k in plan for i, c in plan[k].items() if i == 0
                  for L in c}
        self.assertLessEqual({16, 32, 64, 300}, firsts)

    def test_R124_the_check_reports_a_missing_window(self):
        j = bare_judge()
        pts = plain_points([208 + 16 * x for x in range(30)])
        plan, lens, union = j.window_plan(pts)
        judged = [(i, k, c) for k in plan for i, c in plan[k].items()]
        bds = [{"line": "start"}, {"line": "finish"}]
        self.assertEqual(j.window_coverage(pts, judged, lens, union, bds),
                         [])
        less = [(i, k, c) for i, k, c in judged if not (i <= 7 < k)]
        holes = j.window_coverage(pts, less, lens, union, bds)
        self.assertIn({"length": 16, "from_d": pts[7].d,
                       "to_d": pts[8].d}, holes)
        self.assertEqual([h for h in holes if h["length"] == 16],
                         [{"length": 16, "from_d": pts[7].d,
                           "to_d": pts[8].d}])
        less = [(i, k, c) for i, k, c in judged if i != 0]
        holes = j.window_coverage(pts, less, lens, union, bds)
        self.assertIn({"length": 16, "line": "start"}, holes)
        less = [(i, k, c) for i, k, c in judged if k != len(pts) - 1]
        holes = j.window_coverage(pts, less, lens, union, bds)
        self.assertIn({"length": 16, "line": "finish"}, holes)


class TestFixRound5FailClosed(Base):
    """R124: the server asserts the invariant on every receipt; a violation
    is an internal error that fails closed."""

    def honest_ride(self, **kw):
        pki = sim.make_pki()
        return race([sim.RiderSpec("E1", identity=pki.device())], gun=200,
                    finish=1000, run=1200, pki=pki, **kw)

    def assert_fails_closed(self, rc):
        self.assertFalse(rc["window_coverage"]["holds"])
        self.assertIn("window coverage", rc["eligibility"]["energy"])
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse(rc["origin"]["scored_power_verified"])
        self.assertIn("window coverage",
                      rc["origin"]["not_scored_power_verified"])

    def test_R124_a_coverage_violation_fails_closed(self):
        from unittest import mock
        w = self.honest_ride()
        rc = w.receipt("E1")
        self.assertTrue(rc["window_coverage"]["holds"])
        self.assertTrue(rc["origin"]["scored_power_verified"])
        bad = [{"length": 16, "from_d": 0, "to_d": 1024}]
        with mock.patch.object(srv._Judge, "window_coverage",
                               return_value=bad):
            self.assert_fails_closed(judged(w, "E1"))

    def test_R124_an_unjudged_segment_fails_closed(self):
        from unittest import mock

        def setup(w):
            w.server.race.lines = [sim.server_us(sim.counts(600))]
        w = self.honest_ride(setup=setup)
        rc = w.receipt("E1")
        self.assertEqual(len(rc["segments"]), 2)
        self.assertTrue(rc["origin"]["scored_power_verified"])
        with mock.patch.object(srv._Judge, "segments", return_value=[]):
            self.assert_fails_closed(judged(w, "E1"))


def with_spike(samples, a_us, b_us, dw):
    """The feed's samples with `dw` watts more scored, fresh, in [a, b):
    what a scorer stream shaped by the rider can carry."""
    out = []
    for t0, t1, w_, fresh, ch in samples:
        if t1 <= a_us or t0 >= b_us:
            out.append((t0, t1, w_, fresh, ch))
            continue
        if t0 < a_us:
            out.append((t0, a_us, w_, fresh, ch))
        out.append((max(t0, a_us), min(t1, b_us), w_ + dw, True, ch))
        if t1 > b_us:
            out.append((b_us, t1, w_, fresh, ch))
    return out


def spiked_receipt(w, a_us, b_us, dw, eid="E1"):
    """(receipt, extra race-span scored joules) with a spike injected into
    the feed the server holds; the receipt is a pure function of it."""
    fs = w.entrant(eid).feed
    keep = fs.samples
    fs.samples = with_spike(keep, a_us, b_us, dw)
    try:
        rc = judged(w, eid)
        a, b = w.server.race.gun_us, w.entrant(eid).finished
        extra = srv.ScoredTrace(fs.samples, True).energy(a, b) - \
            srv.ScoredTrace(keep, True).energy(a, b)
    finally:
        fs.samples = keep
    return rc, extra


class TestFixRound5FinishNoOffset(Base):
    """R120 (amended), made reachable by R124: once the finish straddle's
    race side is judged inside the windows ending at the last race point,
    those windows can empty the alignment; the straddle is then judged at
    no offset (a mismatch), never at the wider set before them."""

    def test_R120_no_offset_left_at_the_finish_is_a_straddle_mismatch(self):
        """The windows ending at the last race point fail at every offset
        (a spike inside the last interval, clear of the finish line): the
        finish straddle has no offset left and is a mismatch, never a
        fall-back to a wider set (it was judged verified at the set before
        those windows)."""
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device())], gun=200,
                 finish=1000, run=1200, pki=pki)
        self.assertEqual(boundary(w.receipt("E1"), "finish")["verdict"],
                         srv.V_VERIFIED)
        j = srv._Judge(w.server, w.entrant("E1"), w.now)
        pts = j.chains()[0].points
        k = j.last_before(pts, w.entrant("E1").finished)
        mid = (pts[k - 1].place("hi") + pts[k].place("lo")) // 2
        rc, extra = spiked_receipt(w, mid - 2 * US, mid + 2 * US, 3000)
        self.assertGreater(extra, 10000)
        fin = boundary(rc, "finish")
        self.assertEqual(fin["verdict"], srv.V_MISMATCH)
        self.assertEqual(fin["offsets"],
                         "none survive the windows meeting the line")
        self.assertFalse(rc["origin"]["scored_power_verified"])


class TestFixRound5Alignment(Base):
    """One alignment per chain with no seam at a line (R113, R120
    amended): the forward sets are smoothed back through every window, the
    gun straddle is judged at the first race point's set and the offsets
    it passes at are carried to the finish straddle; segment and decisive
    spans are judged at the set where they end."""

    def test_smoothing_keeps_only_offsets_every_window_allows(self):
        j = bare_judge()
        pts = plain_points([208, 224, 240, 256])       # 1 unit drift a step
        F = {0: list(range(0, 100)), 1: list(range(0, 100)),
             2: list(range(0, 100)), 3: list(range(90, 101))}
        R = j.joint_alignment(pts, F, set(), [], None, None, False)
        self.assertEqual(R[3], list(range(90, 101)))
        self.assertEqual(R[2], list(range(89, 100)))
        self.assertEqual(R[0], list(range(87, 100)))
        # An alignment restarted after a mismatch (S6) is not carried back
        # across the restart.
        R = j.joint_alignment(pts, F, {2.5}, [], None, None, False)
        self.assertEqual(R[0], list(range(0, 100)))


class TestFixRound5Bridge(Base):
    def test_a_straddle_over_a_reopened_session_is_resolution_not_met(self):
        """12.2.6: a merged interval (a session closed and reopened in the
        same boot) has its total verified and its placement "resolution
        not met". Windows over one said so; a gun straddle over one did not
        when it was shorter than the boundary resolution (raised here so
        the length test does not decide it first)."""
        def setup(w):
            w.at_time(185, lambda: w.server.close_entrant("E1", w.now))
            w.at_time(190, lambda: w.server.rejoin("E1", w.now))
        w = race([sim.RiderSpec("E1")], gun=200, finish=900, setup=setup,
                 policy=srv.RacePolicy(boundary_resolution_s=1000))
        rc = w.receipt("E1")
        st = boundary(rc, "start")
        self.assertEqual(st["verdict"], srv.V_RESOLUTION)
        self.assertEqual(st["cause"],
                         "placement (a session reopened in the same boot)")
        self.assertFalse(rc["origin"]["scored_power_verified"])


# Randomised rides (R124). Each is a pure function of its seed.

def random_ride_cfg(seed):
    """Gun and finish at random phases of the checkpoint grid (the device
    boots at a random time), settings changes at random times and just
    before or after each line, scattered or clustered loss, an uplink
    (relay to server) delay of 0 to 2 s (the downlink and the legacy hop
    keep their defaults), intermediate lines, an outage, and on every
    tenth seed an outage long enough that the session reopens in the same
    boot."""
    rng = random.Random(seed)
    reopen = seed % 10 == 9
    gun = 150 + rng.uniform(0, 16)
    fin = gun + (1000 if reopen else rng.choice((420, 520, 640))) + \
        rng.uniform(0, 16)
    lines = sorted(rng.uniform(gun + 60, fin - 60)
                   for _ in range(rng.choice((0, 1, 2))))
    edges = [gun] + lines + [fin]
    changes = sorted(rng.choice(edges) + rng.uniform(-3, 3)
                     if rng.random() < 0.6 else
                     rng.uniform(gun - 10, fin - 5)
                     for _ in range(rng.choice((0, 1, 2, 3))))
    outage = None
    if reopen:
        t = rng.uniform(gun + 100, gun + 250)
        outage = (t, t + rng.uniform(330, 400))
    elif rng.random() < 0.2:
        t = rng.uniform(gun + 40, fin - 200)
        outage = (t, t + rng.uniform(20, 150))
    lk = rng.choice(("none", "scattered", "crossings", "cluster"))
    if lk == "scattered":
        loss = sim.Loss(seed=seed, scattered=rng.uniform(0.03, 0.08))
    elif lk == "crossings":
        loss = sim.Loss(seed=seed, scattered=0.03, crossings=True,
                        crossing_phase_s=rng.uniform(0, 200))
    elif lk == "cluster":
        loss = sim.Loss(seed=seed, clusters=((rng.choice(edges) - 6, 12.0,
                                               0.7),))
    else:
        loss = sim.Loss(seed=seed)
    return {"seed": seed, "gun": gun, "fin": fin,
            "boot": rng.uniform(0, 16),
            "delay": rng.choice((0.0, 0.02, rng.uniform(0, 2))),
            "loss_kind": lk, "loss": loss, "lines": lines,
            "changes": changes, "outage": outage}


def clean_ride(cfg):
    """Nothing in the ride stops "scored power verified" on its own: no
    outage, no two settings changes close enough that an epoch goes
    unreported, and no segment too short to hold two points."""
    ch, edges = cfg["changes"], [cfg["gun"]] + cfg["lines"] + [cfg["fin"]]
    return cfg["outage"] is None and \
        all(b - a > 10 for a, b in zip(ch, ch[1:])) and \
        all(b - a > 40 for a, b in zip(edges, edges[1:]))


_RIDES = {}


def random_ride(seed):
    if seed not in _RIDES:
        cfg = random_ride_cfg(seed)
        pki = sim.make_pki()

        def setup(w):
            settings_changes(cfg["changes"])(w)
            r = w.riders["E1"]
            w.server.race.lines = [sim.server_us(sim.counts(t))
                                   for t in cfg["lines"]]
            if cfg["outage"]:
                w.at_time(cfg["outage"][0], r.disconnect)
                w.at_time(cfg["outage"][1], r.connect)
        spec = sim.RiderSpec("E1", identity=pki.device(), loss=cfg["loss"],
                             up={"delay_s": cfg["delay"]},
                             boot_s=cfg["boot"], connect_s=cfg["boot"] + 1)
        w = race([spec], gun=cfg["gun"], finish=cfg["fin"], pki=pki,
                 run=cfg["fin"] + 120, setup=setup, seed=seed)
        _RIDES[seed] = (cfg, w)
    return _RIDES[seed]


def spike_bounds(w, rc, p=None):
    """The most a spike may add with "scored power verified" still
    claimed: away from the gun and finish, the allowance of the shortest
    window holding it (E_event + f x its verified energy, at the highest
    verified interval power and twice the longest interval) plus 100 J;
    on a gun or finish straddle's race side, also the straddle's
    tolerance and the verified energy on the line's far side (R94: the
    race side may carry the straddle's whole total). Returns (interior
    bound, {line: (race side [a, b) us, bound)})."""
    p = p or srv.RacePolicy()
    ivs = [x for x in rc["intervals"] if x["to_d"] > x["from_d"]]
    pw = max(x["energy_j"] / ((x["to_d"] - x["from_d"]) / 64) for x in ivs)
    longest = max((x["to_d"] - x["from_d"]) / 64 for x in ivs
                  if x["t0_us"] is not None and
                  w.server.race.gun_us <= x["t0_us"] <=
                  w.entrant("E1").finished)
    g = p.g_sched_us(0x0B, "instantaneous") / US
    inner = g * pw + p.tolerance_fraction * pw * max(32, 2 * longest) + 100
    j = srv._Judge(w.server, w.entrant("E1"), w.now)
    at = {q.d: q for c in j.chains() for q in c.points}
    lines = {}
    for bd in rc["boundaries"]:
        far = bd["energy_j"] - bd["race_side_scored_j"]
        lo, hi = bd["race_side_scored_range_j"]
        if bd["line"] == "start":
            side = (bd["at"], at[bd["to_d"]].place("hi"))
        else:
            side = (at[bd["from_d"]].place("lo"), bd["at"])
        lines[bd["line"]] = (side, inner + bd["tolerance_j"] + far +
                             (hi - lo))
    return inner, lines


class TestFixRound5RandomRides(Base):
    """R124 over 50 randomised honest rides: the coverage invariant holds,
    the fail-closed path never fires, every ride is eligible except that
    each tenth one, which reopens after a long outage, is not (R148: the
    lost session has no signed close), and every clean ride claims "scored
    power verified"."""

    SEEDS = range(50)

    def test_R124_coverage_holds_on_honest_rides(self):
        clean = spv = 0
        for seed in self.SEEDS:
            cfg, w = random_ride(seed)
            with self.subTest(seed=seed):
                rc = w.receipt("E1")
                cov = rc["window_coverage"]
                self.assertTrue(cov["holds"], cov["violations"][:4])
                self.assertNotIn("window coverage",
                                 rc["eligibility"]["energy"])
                self.assertNotIn("window coverage",
                                 rc["origin"]["not_scored_power_verified"])
                if seed % 10 == 9:
                    # R148: the session lost in the long outage has no
                    # signed close, and it covers race time.
                    el = rc["eligibility"]
                    self.assertEqual(
                        (el["eligible"], el["settings"], el["energy"],
                         el["chain"]),
                        (False, ["calibration unknown: no signed close"],
                         [], []), el)
                else:
                    self.assertTrue(rc["eligibility"]["eligible"],
                                    rc["eligibility"])
                if not clean_ride(cfg):
                    continue
                clean += 1
                if rc["origin"]["scored_power_verified"]:
                    spv += 1
                    continue
                # Only an honest under-scored window (loss at the scorer)
                # may stop it.
                self.assertEqual(rc["origin"]["not_scored_power_verified"],
                                 ["a window or straddle not verified"])
                rows = rc["windows"] + rc["segments"] + rc["decisive"] + \
                    rc["boundaries"]
                self.assertEqual({x["verdict"] for x in rows} -
                                 {srv.V_VERIFIED}, {srv.V_UNDER})
        self.assertGreaterEqual(clean, 25)
        self.assertGreaterEqual(spv, clean - 3)


class TestFixRound5SpikeSweep(Base):
    """R124, adversarial: on randomised honest rides that claim "scored
    power verified", a short spike (1 to 5 s) is injected into the feed
    ending at, starting at and centred on each of: the gun, the finish, the
    first and last race points, every intermediate line, every statement
    within 20 s of the race, and two random times; whenever the extra
    scored energy exceeds the shortest window's allowance (plus, on a gun
    or finish straddle's race side, that straddle's far-side energy, the
    R94 residual), the ride is not "scored power verified"."""

    SEEDS = range(50)
    RIDES = 14

    def positions(self, w, rc, rng):
        j = srv._Judge(w.server, w.entrant("E1"), w.now)
        pts = [q for c in j.chains() for q in c.points]
        a, b = w.server.race.gun_us, w.entrant("E1").finished
        inside = [q.place() for q in pts if q.place() is not None and
                  a <= q.place() <= b]
        marks = [a, b, inside[0], inside[-1]] + list(w.server.race.lines) + \
            [q.place() for q in pts if q.kind == "stmt" and
             a - 20 * US <= q.place() <= b + 20 * US] + \
            [rng.uniform(a, b) for _ in range(2)]
        out = []
        for m in marks:
            dur = round(rng.uniform(1, 5) * US)
            out += [(m - dur, m), (m, m + dur), (m - dur // 2, m + dur // 2)]
        return [(max(a, x), min(b, y)) for x, y in out if min(b, y) >
                max(a, x)]

    def test_R124_a_spike_above_the_bound_is_never_spv(self):
        rng = random.Random(5)
        done = 0
        for seed in self.SEEDS:
            if done >= self.RIDES:
                break
            cfg, w = random_ride(seed)
            rc0 = w.receipt("E1")
            if not (clean_ride(cfg) and
                    rc0["origin"]["scored_power_verified"]):
                continue
            done += 1
            inner, lines = spike_bounds(w, rc0)
            for x, y in self.positions(w, rc0, rng):
                bound = inner
                for (s0, s1), lb in lines.values():
                    if x < s1 and s0 < y:
                        bound = max(bound, lb)
                for dw in (1.1 * bound / ((y - x) / US),
                           rng.choice((1000, 2500, 4000))):
                    rc, extra = spiked_receipt(w, x, y, round(dw))
                    spv = rc["origin"]["scored_power_verified"]
                    with self.subTest(seed=seed, x=x, y=y, dw=round(dw)):
                        self.assertFalse(spv and extra > bound,
                                         (extra, bound))
        self.assertEqual(done, self.RIDES)


# ── fix round 6 (rulings R139-R141) ────────────────────────────────────────


def srv_s(t):
    return sim.server_us(sim.counts(t))


def drop_checkpoints(a, b):
    """A relay tamper dropping every checkpoint page received in [a, b) s."""
    return dropper(lambda p, t: a <= t < b and p[0] == pv.PAGE_SESSION
                   and not p[1] & 0x80)


def moved_receipt(w, src, dst, joules, eid="E1"):
    """(receipt, joules gained in `dst`) with `joules` of scored energy
    moved from server span `src` to `dst` (seconds): the total over the
    two is unchanged."""
    fs = w.entrant(eid).feed
    keep = fs.samples
    (a, b), (c, d) = src, dst
    s1 = with_spike(keep, srv_s(a), srv_s(b), -round(joules / (b - a)))
    fs.samples = with_spike(s1, srv_s(c), srv_s(d), round(joules / (d - c)))
    try:
        rc = w.receipt(eid)
        gain = srv.ScoredTrace(fs.samples, True).energy(srv_s(c), srv_s(d)) \
            - srv.ScoredTrace(keep, True).energy(srv_s(c), srv_s(d))
    finally:
        fs.samples = keep
    return rc, gain


def line_ride(drop=None, power=None, decisive=None, lines=None, **kw):
    pki = sim.make_pki()

    def setup(w):
        if decisive:
            w.server.race.decisive = [(srv_s(a), srv_s(b), t)
                                      for a, b, t in decisive]
        if lines:
            w.server.race.lines = [srv_s(x) for x in lines]
    up = {"tamper": drop_checkpoints(*drop)} if drop else {}
    return race([sim.RiderSpec("E1", identity=pki.device(), up=up,
                               power=power, **kw)],
                gun=200, finish=1000, pki=pki, run=1200, setup=setup)


class TestFixRound6Decisive(Base):
    """R139 (round-5 security review, HIGH): the relay drops the
    checkpoints around a decisive line, so one 28 s interval holds it and
    scored energy moved across the line inside it is seen by no window;
    with no required T the honest 16 s grid does the same. A decisive
    window's timing test now adds both straddles' far-side bound, the
    required T covers the straddle intervals, and a decisive straddle over
    2 x T is "resolution not met (boundary)"."""

    def test_R139_6kJ_moved_into_the_decisive_window_is_not_verified(self):
        w = line_ride(drop=(578, 603), decisive=[(600, 700, 1)])
        rc, gain = moved_receipt(w, (577, 599), (600.6, 603.4), 6000)
        self.assertGreater(gain, 5900)
        self.assertNotEqual(rc["decisive"][0]["verdict"], srv.V_VERIFIED)
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R139_a_pre_line_effort_credited_inside_is_not_verified(self):
        w = line_ride(drop=(578, 603), decisive=[(600, 700, 1)],
                      power=lambda t: 900 if 576 <= t < 600 else 250)
        rc, gain = moved_receipt(w, (576.5, 599.5), (600.6, 603.4), 17000)
        self.assertGreater(gain, 16900)
        self.assertNotEqual(rc["decisive"][0]["verdict"], srv.V_VERIFIED)
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R139_a_straddle_over_2T_is_resolution_boundary(self):
        rc = line_ride(drop=(578, 603),
                       decisive=[(600, 700, 1)]).receipt("E1")
        d = rc["decisive"][0]
        st = d["straddles"][0]
        self.assertEqual(st["seconds"], 28.0)
        self.assertEqual(st["verdict"], srv.V_RESOLUTION)
        self.assertTrue(st["cause"].startswith("boundary"))
        self.assertEqual(d["verdict"], srv.V_RESOLUTION)
        self.assertIn("boundary", d["cause"])

    def test_R139_no_required_T_pre_line_effort_is_not_verified(self):
        """Through the real scorer: 900 W genuinely ridden in the 8 s
        before the line, reported as 250 W there and x3.97 after it."""
        def tamper(line, t_s):
            out = [line]
            for f in (inflate(250 / 900, 592, 600),
                      inflate(3.97, 600.5, 607.5)):
                out = [y for x in out for y in f(x, t_s)]
            return out
        w = line_ride(decisive=[(600, 700, None)],
                      power=lambda t: 900 if 592 <= t < 600 else 250,
                      legacy={"tamper": tamper})
        rc = w.receipt("E1")
        d = rc["decisive"][0]
        self.assertNotEqual(d["verdict"], srv.V_VERIFIED, d["straddles"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R139_an_honest_window_at_T16_is_resolution_not_met(self):
        """The accepted consequence: no required T, the 16 s grid's
        straddles cannot meet the inflation a decisive window must
        detect."""
        rc = line_ride(decisive=[(600, 700, None)]).receipt("E1")
        d = rc["decisive"][0]
        self.assertEqual(d["verdict"], srv.V_RESOLUTION)
        self.assertIn("timing", d["cause"])
        self.assertGreater(d["boundary_gap_j"], 0)
        self.assertTrue(rc["eligibility"]["eligible"])

    def test_R139_an_honest_300s_window_at_required_T4_is_verified(self):
        rc = line_ride(decisive=[(500, 800, 1)]).receipt("E1")
        d = rc["decisive"][0]
        self.assertEqual(d["verdict"], srv.V_VERIFIED, d.get("cause"))
        self.assertTrue(rc["origin"]["scored_power_verified"])

    def test_R139_the_required_T_covers_the_straddle_intervals(self):
        """The first point inside the window still under the old T: the
        inner-points check (from the second point on) missed it."""
        from unittest import mock
        w = line_ride(decisive=[(500, 800, 1)])
        orig = srv._Judge.chains

        def chains(judge):
            cs = orig(judge)
            for c in cs:
                i = judge.first_after(c.points, srv_s(500))
                c.points[i].t_code = 3
            return cs
        with mock.patch.object(srv._Judge, "chains", chains):
            rc = w.receipt("E1")
        d = rc["decisive"][0]
        self.assertEqual(d["verdict"], srv.V_RESOLUTION)
        self.assertTrue(any("required T" in c for c in d["cause"]))

    def test_R139_the_required_T_covers_the_finish_straddle_interval(self):
        """The finish-side twin (round-6 conformance LOW 1): the required
        T has lapsed at the first point after the window's end, the far
        point of its finish straddle."""
        from unittest import mock
        w = line_ride(decisive=[(500, 800, 1)])
        orig = srv._Judge.chains

        def chains(judge):
            cs = orig(judge)
            for c in cs:
                ka = judge.first_after(c.points, srv_s(800))
                c.points[ka].t_code = 3
            return cs
        with mock.patch.object(srv._Judge, "chains", chains):
            rc = w.receipt("E1")
        d = rc["decisive"][0]
        self.assertEqual(d["verdict"], srv.V_RESOLUTION)
        self.assertTrue(any("required T" in c for c in d["cause"]))


class TestFixRound6LineResiduals(Base):
    """R140 (accepted residual for M1): the far-side move across a gun,
    finish or intermediate line is reported per line and per segment as
    far_max_j. Ported from the round-5 security review's SegmentLineDrop,
    which asserted "not verified": under R140 the segment stays verified
    and its reported bound covers the energy moved."""

    def test_R140_a_segments_far_max_bounds_the_moved_energy(self):
        w = line_ride(drop=(578, 603), lines=[600, 660])
        rc, gain = moved_receipt(w, (577, 599), (600.6, 603.4), 6000)
        self.assertGreater(gain, 5900)
        seg = rc["segments"][1]
        self.assertEqual((seg["from_us"], seg["to_us"]),
                         (srv_s(600), srv_s(660)))
        self.assertGreaterEqual(seg["far_max_j"], gain)
        res = {(r["line"], r["at"]): r["far_max_j"]
               for r in rc["line_residuals"]}
        self.assertGreaterEqual(res[("intermediate", srv_s(600))], gain)
        self.assertEqual({k[0] for k in res},
                         {"start", "intermediate", "finish"})
        self.assertEqual(len(res), 4)


class TestFixRound6Source(Base):
    """R141: a straddle's race side takes a window's source check. The
    round-5 conformance review relabelled the scored samples on the gun
    side of an honest race as device 4242: SPV stayed true."""

    def test_R141_a_foreign_channel_on_the_gun_side_is_not_spv(self):
        w = line_ride()
        rc0 = w.receipt("E1")
        self.assertTrue(rc0["origin"]["scored_power_verified"])
        j = srv._Judge(w.server, w.entrant("E1"), w.now)
        pts = j.chains()[0].points
        first = pts[j.first_after(pts, w.server.race.gun_us)]
        a, b = w.server.race.gun_us, first.place("lo")
        fs = w.entrant("E1").feed
        keep = fs.samples
        alien = pv.Channel(4242, 0x0B, 5)
        fs.samples = [(t0, t1, w_, fr, alien if t0 < b and a < t1 else ch)
                      for t0, t1, w_, fr, ch in keep]
        try:
            rc = judged(w, "E1")
        finally:
            fs.samples = keep
        st = boundary(rc, "start")
        self.assertEqual(st["source"], srv.V_UNVERIFIED_SOURCE)
        self.assertEqual(st["verdict"], srv.V_UNVERIFIED_SOURCE)
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R141_a_foreign_channel_at_an_intermediate_line_marks_the_segment(
            self):
        """Segment level (round-6 conformance LOW 2): the scored samples
        between the 600 s line and the first point certainly after it, the
        race side of the second segment's start straddle, relabelled as
        device 4242. The segment's own span starts at that point, so only
        its straddle sees them: the segment row is "unverified source"."""
        w = line_ride(lines=[600])
        rc0 = w.receipt("E1")
        self.assertEqual(rc0["segments"][1]["verdict"], srv.V_VERIFIED)
        j = srv._Judge(w.server, w.entrant("E1"), w.now)
        pts = j.chains()[0].points
        a = srv_s(600)
        b = pts[j.first_after(pts, a)].place("lo")
        fs = w.entrant("E1").feed
        keep = fs.samples
        alien = pv.Channel(4242, 0x0B, 5)
        # Only samples ending by b: none reaches the segment's own span.
        fs.samples = [(t0, t1, w_, fr, alien if a < t1 <= b else ch)
                      for t0, t1, w_, fr, ch in keep]
        try:
            rc = judged(w, "E1")
        finally:
            fs.samples = keep
        seg = rc["segments"][1]
        self.assertEqual(seg["from_us"], a)
        self.assertEqual(seg["straddles"][0]["verdict"],
                         srv.V_UNVERIFIED_SOURCE)
        self.assertEqual(seg["verdict"], srv.V_UNVERIFIED_SOURCE)
        self.assertFalse(rc["origin"]["scored_power_verified"])


class TestFixRound6Alignment(Base):
    """Receipt-level checks of the one alignment (conformance LOW-4, R137,
    R141). A spike split across a point at about 400 s narrows the
    alignment there. The segment ending just before (at the 300 s line) is
    judged at the set smoothed back to it from that point: far narrower
    than its own forward set, and narrower than the set at the finish,
    which drift has widened over the 600 s since. Removing the backward
    smoothing, or judging spans at the chain's final set instead of where
    they end, fails it. (The gun-to-finish carry is shadowed here: with
    R135 a gun straddle that fails at an offset also fails the windows
    from the first race point there.)"""

    def test_R137_segments_are_judged_at_the_smoothed_set_where_they_end(
            self):
        pki = sim.make_pki()

        def setup(w):
            w.server.race.lines = [srv_s(300)]
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                up={"delay_s": 2.0}, power=lambda t: 1000)],
                 gun=200, finish=1000, run=1200, pki=pki, setup=setup)
        rc0 = w.receipt("E1")
        j = srv._Judge(w.server, w.entrant("E1"), w.now)
        pts = j.chains()[0].points
        m = min(pts, key=lambda q: abs(q.place() - srv_s(400))).place()
        rc, _extra = spiked_receipt(w, m - US // 2, m + US // 2, 1350)
        self.assertTrue(rc["origin"]["scored_power_verified"])

        def width(row):
            lo, hi = row["offsets_c64"]
            return hi - lo
        s0, s1 = rc["segments"]
        # Smoothed back through every window: far narrower than the
        # honest (unconstrained) set at the same point ...
        self.assertLess(width(s0), width(rc0["segments"][0]) - 50)
        # ... and judged where it ends: narrower than the set at the
        # finish, 600 s of drift from the spike.
        self.assertLess(width(s0), width(s1) - 30)

    def test_R137_a_live_receipt_smooths_back_without_a_finish(self):
        """With no finish yet there is no finish straddle to carry back:
        the segment still sees the spike's narrowing, through the backward
        smoothing alone (to within the drift from 300 s to 400 s)."""
        pki = sim.make_pki()

        def setup(w):
            w.server.race.lines = [srv_s(300)]
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                up={"delay_s": 2.0}, power=lambda t: 1000)],
                 gun=200, finish=None, run=900, pki=pki, setup=setup)
        rc0 = w.receipt("E1")
        j = srv._Judge(w.server, w.entrant("E1"), w.now)
        pts = j.chains()[0].points
        m = min(pts, key=lambda q: abs(q.place() - srv_s(400))).place()
        fs = w.entrant("E1").feed
        keep = fs.samples
        fs.samples = with_spike(keep, m - US // 2, m + US // 2, 1350)
        try:
            rc = w.receipt("E1")
        finally:
            fs.samples = keep
        self.assertNotIn("finish", {b["line"] for b in rc["boundaries"]})
        lo0, hi0 = rc0["segments"][0]["offsets_c64"]
        lo, hi = rc["segments"][0]["offsets_c64"]
        self.assertLess(hi - lo, (hi0 - lo0) // 2 - 20)

    def test_R141_the_finish_straddles_narrowing_reaches_earlier_spans(
            self):
        """Scored energy moved from early in the last interval to just
        after the last race point: the finish straddle passes only at the
        offsets that put it in the last window; a segment ending before
        that point sees those offsets."""
        pki = sim.make_pki()

        def setup(w):
            w.server.race.lines = [srv_s(975)]
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                up={"delay_s": 2.0})],
                 gun=200, finish=1000, run=1200, pki=pki, setup=setup)
        rc0 = w.receipt("E1")
        fin = boundary(rc0, "finish")
        j = srv._Judge(w.server, w.entrant("E1"), w.now)
        pts = j.chains()[0].points
        k = j.last_before(pts, w.entrant("E1").finished)
        q, qp = pts[k], pts[k - 1]
        S = fin["energy_j"] - fin["race_side_scored_range_j"][1] + \
            fin["tolerance_j"] + 300
        fs = w.entrant("E1").feed
        keep = fs.samples
        s1 = with_spike(keep, q.place() - US // 5, q.place() + US // 5,
                        round(S / 0.4))
        start, end = qp.place() - US // 2, q.place("lo") - US // 4
        fs.samples = with_spike(s1, start, end,
                                -round(S * US / (end - start)))
        try:
            rc = judged(w, "E1")
        finally:
            fs.samples = keep
        lo0 = rc0["segments"][0]["offsets_c64"][0]
        self.assertGreater(rc["segments"][0]["offsets_c64"][0], lo0 + 40)


class TestFixRound6SpanExcess(Base):
    """Conformance LOW-2 (R135 for spans): a segment starting at the gun
    carries the gun straddle's race-side excess. Here the straddle passes
    on its own (excess under its tolerance) and the segment's own excess is
    under its allowance; together they are over it."""

    def test_R135_a_segment_from_the_gun_carries_the_straddle_excess(self):
        w = line_ride(lines=[300])
        rc0 = w.receipt("E1")
        st = boundary(rc0, "start")
        seg0 = rc0["segments"][0]
        self.assertEqual(seg0["verdict"], srv.V_VERIFIED)
        add = st["energy_j"] - st["race_side_scored_range_j"][0] + 200
        fs = w.entrant("E1").feed
        keep = fs.samples
        g = w.server.race.gun_us
        j = srv._Judge(w.server, w.entrant("E1"), w.now)
        pts = j.chains()[0].points
        first = pts[j.first_after(pts, g)]
        a, b = g + US // 5, first.place("lo") - US // 5
        s1 = with_spike(keep, a, b, round(add * US / (b - a)))
        span_excess = seg0["allowance_j"] - 120
        fs.samples = with_spike(s1, srv_s(250), srv_s(252),
                                round(span_excess / 2))
        try:
            rc = judged(w, "E1")
        finally:
            fs.samples = keep
        st = boundary(rc, "start")
        self.assertLessEqual(st["excess_j"], st["tolerance_j"])
        seg = rc["segments"][0]
        self.assertTrue(seg["straddles"][0]["verdict"] == srv.V_VERIFIED)
        self.assertIn(seg["verdict"], (srv.V_MISMATCH, srv.V_HELD))
        self.assertGreater(seg["straddle_excess_j"], 150)

    def test_R166_long_gun_straddle_blocks_eligibility(self):
        rc = line_ride(drop=(150, 235)).receipt("E1")
        self.assertGreater(boundary(rc, "start")["seconds"], 64)
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertIn("straddle too long at the start line",
                      rc["eligibility"]["energy"])

    def test_R166_an_interior_gap_counts_against_eligibility(self):
        rc = line_ride(drop=(320, 660)).receipt("E1")
        self.assertTrue(all(b["seconds"] < 64 for b in rc["boundaries"]))
        self.assertTrue(all(row["close"] for row in rc["calibration"]["sessions"]))
        self.assertEqual(rc["coverage"]["not_covered_s"], 0)
        self.assertGreater(rc["eligibility"]["excluded_s"], 300)
        self.assertEqual(rc["eligibility"]["race"], ["long gaps: excluded time"])
        self.assertFalse(rc["eligibility"]["eligible"])


# ── fix round 7 (ruling R148) ──────────────────────────────────────────────


def close_frames():
    """A relay tamper dropping every transfer frame of the signed close
    (what a close starved by the other slot, R146, looks like)."""
    return dropper(lambda p, t: response(p) is not None and
                   response(p).kind == pv.KIND_CLOSE)


def no_downlink_after(t_s):
    """A downlink tamper: nothing from the server reaches the relay after
    t_s, so the close command never reaches the device and the session
    expires."""
    def tamper(line, t):
        return [] if t >= t_s else [line]
    return tamper


def excursion_ride(up=None, down=None, run=900, excursion=True,
                   tight=True):
    """Gun 200 s, finish 700 s. dev_norm 3 (threshold 8) in every
    statement; with `excursion`, 9 from 400 s to 650 s, inside the
    threshold, so no epoch bump and no notice: only the signed close's
    dev_norm range shows it. `tight`: the policy permits (0, 5)."""
    pki = sim.make_pki()
    pol = srv.RacePolicy(settings=srv.SettingsPolicy(
        dev_norm_range=(0, 5))) if tight else None

    def setup(w):
        if excursion:
            r = w.riders["E1"]
            w.at_time(400, lambda: r.device.dev_norm(r.device_at(), 9))
            w.at_time(650, lambda: r.device.dev_norm(r.device_at(), 3))
    spec = sim.RiderSpec("E1", identity=pki.device(),
                         up={"tamper": up} if up else {},
                         down={"tamper": down} if down else {})
    return race([spec], gun=200, finish=700, pki=pki, policy=pol, run=run,
                setup=setup).receipt("E1")


def outage_ride(a_s, b_s, gun, fin):
    """An honest ride with an outage long enough that the session is lost
    (idle timeout) and reopens in the same boot."""
    pki = sim.make_pki()

    def setup(w):
        r = w.riders["E1"]
        w.at_time(a_s, r.disconnect)
        w.at_time(b_s, r.connect)
    return race([sim.RiderSpec("E1", identity=pki.device())], gun=gun,
                finish=fin, pki=pki, run=fin + 200,
                setup=setup).receipt("E1")


class TestFixRound7NoSignedClose(Base):
    """R148 (round-6 security review, HIGH: NoSignedClose). A session with
    no verified signed close was credited as if closed: "eligible" and
    "scored power verified" with calibration unknown. The signed close is
    the only record of the session's dev_norm range and last-statement
    fields, so a relay dropping its frames (or a radio on the other slot
    starving it, R146) hid a calibration excursion. Now: not scored power
    verified ("no signed close"), calibration "unknown", not eligible; and
    "preliminary" while the close is still due within the close hold."""

    WHY = "calibration unknown: no signed close"

    def test_R148_control_the_close_reports_the_excursion(self):
        rc = excursion_ride()
        self.assertEqual(rc["calibration"]["sessions"][0]["range"], [3, 9])
        self.assertIn("calibration ineligible",
                      rc["eligibility"]["settings"])
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R148_close_dropped_is_not_spv(self):
        """The relay drops the signed close's frames; its echo and the
        final page verify, so the finish itself is "verified"."""
        rc = excursion_ride(up=close_frames())
        self.assertEqual(rc["sessions"][0]["closure"], srv.V_NO_CLOSURE)
        self.assertEqual(rc["finish"]["finish"], "verified")
        cal = rc["calibration"]["sessions"][0]
        self.assertEqual((cal["eligibility"], cal.get("race")),
                         ("unknown", True))
        self.assertFalse(rc["origin"]["scored_power_verified"])
        self.assertIn("no signed close",
                      rc["origin"]["not_scored_power_verified"])

    def test_R148_close_dropped_is_not_eligible(self):
        """Under the dev_norm limit the close would have shown the
        excursion: unknown calibration is not eligible."""
        rc = excursion_ride(up=close_frames())
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertIn(self.WHY, rc["eligibility"]["settings"])

    def test_R148_default_policy_close_dropped_is_not_eligible_or_spv(self):
        """No dev_norm limit and no excursion: still unknown, so neither
        eligible nor scored power verified (the 7a acceptance condition:
        a starved close denies verification, never yields it)."""
        rc = excursion_ride(up=close_frames(), excursion=False, tight=False)
        self.assertEqual(rc["sessions"][0]["closure"], srv.V_NO_CLOSURE)
        self.assertTrue(rc["energy_coverage"][0]["tail_unverified"])
        self.assertEqual(rc["eligibility"]["settings"], [self.WHY])
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R148_expired_session_is_final_not_eligible_not_spv(self):
        """The close command never reaches the device; the session
        expires and a later checkpoint bounds the finish. No close can
        come, so the receipt is final."""
        rc = excursion_ride(down=no_downlink_after(699), run=1200,
                            excursion=False, tight=False)
        self.assertEqual(rc["sessions"][0]["closure"], srv.V_NO_CLOSURE)
        self.assertEqual(rc["sessions"][0]["state"], "ended")
        self.assertEqual(rc["finish"]["finish"], "bounded by a checkpoint")
        self.assertFalse(rc["preliminary"])
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse(rc["origin"]["scored_power_verified"])
        self.assertIn("no signed close",
                      rc["origin"]["not_scored_power_verified"])

    def test_R148_a_close_still_due_is_preliminary(self):
        """200 s after the close was sent the session is still active and
        the device may still hold the close: preliminary."""
        rc = excursion_ride(up=close_frames(), excursion=False, tight=False)
        self.assertEqual(rc["sessions"][0]["state"], "active")
        self.assertTrue(rc["calibration"]["sessions"][0].get("close_due"))
        self.assertTrue(rc["preliminary"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R148_after_the_close_hold_the_receipt_is_final(self):
        """700 s after the close was sent even a close held by the relay
        until the session's idle timeout would be past its hold: final, and
        still neither eligible nor scored power verified."""
        rc = excursion_ride(up=close_frames(), excursion=False, tight=False,
                            run=1400)
        self.assertIs(rc["calibration"]["sessions"][0].get("close_due"),
                      False)
        self.assertFalse(rc["preliminary"])
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R148_a_reopened_sessions_unclosed_session_counts(self):
        """The session lost in a 420 s outage inside the race has no
        signed close: it covers race time, so the ride is not eligible."""
        rc = outage_ride(500, 920, 200, 1500)
        self.assertEqual([s["closure"] for s in rc["sessions"]],
                         [srv.V_NO_CLOSURE, "closed"])
        cal = rc["calibration"]["sessions"][0]
        self.assertEqual((cal["eligibility"], cal.get("race")),
                         ("unknown", True))
        self.assertEqual(rc["eligibility"]["settings"], [self.WHY])
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R148_control_an_unclosed_session_before_the_gun_costs_nothing(
            self):
        """The session lost before the gun covers no race time."""
        rc = outage_ride(80, 460, 700, 1200)
        self.assertEqual([s["closure"] for s in rc["sessions"]],
                         [srv.V_NO_CLOSURE, "closed"])
        self.assertEqual(rc["calibration"]["sessions"][0]["eligibility"],
                         "unknown")
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])
        self.assertTrue(rc["origin"]["scored_power_verified"])


class TestFixRound7Reporting(Base):
    """Round-6 review nits: a decisive row's worse verdict is never
    relabelled "resolution not met" (security LOW); line_residuals lists
    every line, null when unbounded, the largest across chains."""

    def test_decisive_mismatch_is_not_relabelled_by_the_required_T(self):
        from unittest import mock
        w = line_ride(decisive=[(500, 800, 1)])
        orig = srv._Judge.chains

        def chains(judge):
            cs = orig(judge)
            for c in cs:
                i = judge.first_after(c.points, srv_s(500))
                c.points[i].t_code = 3
            return cs
        fs = w.entrant("E1").feed
        keep = fs.samples
        fs.samples = with_spike(keep, srv_s(600), srv_s(660), 400)
        try:
            with mock.patch.object(srv._Judge, "chains", chains):
                rc = w.receipt("E1")
        finally:
            fs.samples = keep
        d = rc["decisive"][0]
        self.assertIn(d["verdict"], (srv.V_MISMATCH, srv.V_HELD))
        self.assertTrue(any("required T" in c for c in d["cause"]))

    def test_line_residuals_list_every_line_null_when_unbounded(self):
        w = line_ride(lines=[600, 660])
        j = srv._Judge(w.server, w.entrant("E1"), w.now)
        rows = j.line_residuals([], [])
        self.assertEqual([(r["line"], r["far_max_j"]) for r in rows],
                         [("start", None), ("intermediate", None),
                          ("intermediate", None), ("finish", None)])

    def test_line_residuals_take_the_largest_across_chains(self):
        w = line_ride()
        j = srv._Judge(w.server, w.entrant("E1"), w.now)
        g = w.server.race.gun_us
        rows = j.line_residuals([{"line": "start", "at": g,
                                  "far_max_j": 900.0},
                                 {"line": "start", "at": g,
                                  "far_max_j": 100.0}], [])
        self.assertEqual(rows[0], {"line": "start", "at": g,
                                   "far_max_j": 900.0})


# ── fix round 7b (R148 clarified) ──────────────────────────────────────────


def drop_down_close(slot):
    """A downlink tamper dropping the server's close (and release) for
    one slot: that session never signs a close."""
    def tamper(line, t):
        try:
            rec = pv.parse_record(line)
        except (pv.MalformedError, ValueError):
            return [line]
        if isinstance(rec, pv.Send):
            f = rec.p
            if len(f) >= 4 and f[0] == pv.PAGE_TRANSFER and \
                    (f[2] >> 4) == pv.OP_SESSION_CTL and \
                    (f[3] >> 5) & 3 == pv.SUBOP_CLOSE and \
                    (f[3] >> 7) & 1 == slot:
                return []
        return [line]
    return tamper


def gate_later_openings(until_s, first=26):
    """An uplink tamper passing the first `first` opening-statement
    frames (slot 0's opening) and dropping every later one received
    before `until_s`: slot 1's openings are abandoned until then."""
    seen = {"n": 0}

    def tamper(line, t):
        p = rx_page(line)
        if p is not None and t < until_s:
            r = response(p)
            if r is not None and r.kind == pv.KIND_STATEMENT:
                if seen["n"] < first:
                    seen["n"] += 1
                    return [line]
                return []
        return [line]
    return tamper


def two_slot_ride(up=None, down=None, excursion=None, tight=False,
                  setup2=None):
    """Two concurrent slots opened in the pen (gun 200 s, finish 1100 s).
    `excursion`: (a, b) seconds of dev_norm 9 inside the threshold of 3,
    which only a close reports; `tight` limits dev_norm to (0, 5)."""
    pki = sim.make_pki()
    pol = srv.RacePolicy(settings=srv.SettingsPolicy(
        dev_norm_range=(0, 5))) if tight else None

    def setup(w):
        w.server.request_sessions("E1", 2)
        r = w.riders["E1"]
        if excursion:
            w.at_time(excursion[0],
                      lambda: r.device.dev_norm(r.device_at(), 9))
            w.at_time(excursion[1],
                      lambda: r.device.dev_norm(r.device_at(), 3))
        if setup2:
            setup2(w)
    spec = sim.RiderSpec("E1", identity=pki.device(),
                         up={"tamper": up} if up else {},
                         down={"tamper": down} if down else {})
    return race([spec], gun=200, finish=1100, pki=pki, policy=pol,
                setup=setup, run=1500).receipt("E1")


class TestFixRound7bR148Clarified(Base):
    """R148 clarified (round-7 re-checks, HIGH). unclosed() ended a
    session at its successor's creation, so with two concurrent slots (or
    an abandoned or decoy second opening) created before the gun the
    first session counted as covering no race time and dropping its close
    left the ride eligible and SPV, hiding a dev_norm excursion only that
    close would report. Coverage is now the session's own verified life.
    Also (b) a close reporting dev_norm unavailable is not eligible under
    a dev_norm limit, and (c) a close stays due until a relay-held close's
    hold could have ended."""

    def test_R148a_two_slots_the_earlier_sessions_close_dropped(self):
        rc = two_slot_ride(down=drop_down_close(0))
        cal = rc["calibration"]["sessions"][0]
        self.assertEqual((cal["close"], cal["race"]), (False, True))
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R148a_hidden_calibration_excursion_is_not_eligible(self):
        """Slot 1's opening held off until 600 s, after an excursion at
        205-235 s, so its own close is clean; slot 0's close dropped."""
        rc = two_slot_ride(up=gate_later_openings(600),
                           down=drop_down_close(0), excursion=(205, 235),
                           tight=True)
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R148a_control_the_excursion_with_both_closes(self):
        rc = two_slot_ride(excursion=(205, 235), tight=True)
        self.assertIn("calibration ineligible",
                      rc["eligibility"]["settings"])
        self.assertFalse(rc["eligibility"]["eligible"])

    def test_R148a_abandoned_openings_do_not_shorten_coverage(self):
        """Every later opening is dropped for the whole ride: only
        abandoned openings follow slot 0, whose close is dropped."""
        rc = two_slot_ride(up=gate_later_openings(10 ** 6),
                           down=drop_down_close(0))
        self.assertGreater(len(rc["sessions"]), 1)
        self.assertEqual([c["session"] for c in
                          rc["calibration"]["sessions"]], [0])
        self.assertTrue(rc["calibration"]["sessions"][0]["race"])
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R148b_close_reporting_dev_norm_unavailable(self):
        """dev_norm unavailable from 400 s to 650 s: the close flags it,
        so under a dev_norm limit its calibration is unknown."""
        def setup(w):
            r = w.riders["E1"]
            w.at_time(400, lambda: r.device.dev_norm(
                r.device_at(), pv.DEV_NORM_UNAVAILABLE))
            w.at_time(650, lambda: r.device.dev_norm(r.device_at(), 3))
        rcs = {}
        for tight in (True, False):
            pki = sim.make_pki()
            pol = srv.RacePolicy(settings=srv.SettingsPolicy(
                dev_norm_range=(0, 5))) if tight else None
            rcs[tight] = race([sim.RiderSpec("E1", identity=pki.device())],
                              gun=200, finish=700, pki=pki, policy=pol,
                              run=900, setup=setup).receipt("E1")
        cal = rcs[True]["calibration"]["sessions"][0]
        self.assertTrue(cal["close"])
        self.assertEqual(cal["eligibility"], "unknown")
        self.assertIn("calibration unknown: dev_norm unavailable",
                      rcs[True]["eligibility"]["settings"])
        self.assertFalse(rcs[True]["eligibility"]["eligible"])
        # Control: no dev_norm limit, the value is not needed.
        self.assertTrue(rcs[False]["eligibility"]["eligible"],
                        rcs[False]["eligibility"])

    def test_R148e_endless_close_repeats_do_not_keep_it_preliminary(self):
        """Conformance MEDIUM 1, R148 clarified (e): the uplink goes silent
        just after the finish, so no echo of the close ever comes and the
        server repeats it. While the device could still hold a signed
        close the receipt is preliminary; past the bound anchored on the
        last confirmed accept the closing session ends and the receipt is
        final, not eligible, not SPV."""
        pki = sim.make_pki()
        w = sim.World([sim.RiderSpec(
            "E1", identity=pki.device(),
            up={"tamper": lambda line, t: [] if t >= 701 else [line]})],
            seed=1, trust_ctx=pki.context())
        w.gun_at(200)
        w.finish_at("E1", 700)
        w.run(900)
        r = w.entrant("E1").sessions[0]
        life, hold = srv.device_hold_bounds(r, w.server.p,
                                            w.entrant("E1").rt_us)
        self.assertEqual(hold - r.last_confirm,
                         (srv.IDLE_S + w.server.p.idle_margin_s +
                          w.server.p.close_retry_s) * srv.US +
                         srv.ver.CLOSE_HOLD_US)
        rc = w.receipt("E1")
        self.assertTrue(rc["calibration"]["sessions"][0]["close_due"])
        self.assertTrue(rc["preliminary"])
        w.run(1600)
        self.assertGreater(w.now, hold)
        self.assertIn("device-hold bound", r.ended or "")
        w.finish_feeds()       # an open feed alone keeps it preliminary
        rc = w.receipt("E1")
        self.assertFalse(rc["calibration"]["sessions"][0]["close_due"])
        self.assertFalse(rc["preliminary"])
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R148e_the_bound_counts_every_counter_ahead(self):
        """Conformance MEDIUM 2: the server may be up to six counters
        ahead of the last confirmed accept (12.1.10); a relay holding each
        until just before the idle timeout delays the device's accept of
        the n-th by n x IDLE_S. The bounds count each one."""
        import types
        p = srv.RacePolicy()
        vs = types.SimpleNamespace(next_counter=11, confirmed=4,
                                   close_counter=10)
        r = types.SimpleNamespace(vs=vs, last_confirm=1000 * srv.US,
                                  opened_at=10, created=0)
        # A slow relay: the round trip (10 s) is over close_retry_s and
        # counts.
        life, hold = srv.device_hold_bounds(r, p, 10 * srv.US)
        slack = (p.idle_margin_s + max(p.close_retry_s, 10)) * srv.US
        self.assertEqual(life, 1000 * srv.US + 7 * srv.IDLE_S * srv.US +
                         slack)
        self.assertEqual(hold, 1000 * srv.US + 6 * srv.IDLE_S * srv.US +
                         srv.ver.CLOSE_HOLD_US + slack)
        vs.close_counter = None
        self.assertIsNone(srv.device_hold_bounds(r, p, 0)[1])
        # With no confirmed accept yet, the opening is the anchor.
        r.last_confirm = None
        self.assertEqual(srv.device_hold_bounds(r, p, 0)[0],
                         10 + 7 * srv.IDLE_S * srv.US +
                         (p.idle_margin_s + p.close_retry_s) * srv.US)

    def test_R148_a_live_session_with_no_close_sent_is_preliminary(self):
        """Mid-race, before the finish: no close has been sent, so one is
        still due (conformance L1)."""
        pki = sim.make_pki()
        w = sim.World([sim.RiderSpec("E1", identity=pki.device())], seed=1,
                      trust_ctx=pki.context())
        w.gun_at(200)
        w.finish_at("E1", 700)
        w.run(600)
        self.assertIsNone(w.entrant("E1").sessions[0].close_sent_at)
        rc = w.receipt("E1")
        self.assertTrue(rc["calibration"]["sessions"][0]["close_due"])
        self.assertTrue(rc["preliminary"])
        self.assertFalse(rc["eligibility"]["eligible"])


# ── fix round 7c (R148 clarified further, d-g) ─────────────────────────────


def tight_policy(**kw):
    return srv.RacePolicy(settings=srv.SettingsPolicy(dev_norm_range=(0, 5)),
                          **kw)


def dev_norm_excursion(w, a, b):
    r = w.riders["E1"]
    w.at_time(a, lambda: r.device.dev_norm(r.device_at(), 9))
    w.at_time(b, lambda: r.device.dev_norm(r.device_at(), 3))


def bridged_ride(out_a, out_b, gun, fin, exc=None, pol=None):
    """An outage from out_a to out_b: the session is lost and a successor
    joins the chain through a bridge (the round-7b security review's F1
    ride)."""
    pki = sim.make_pki()

    def setup(w):
        r = w.riders["E1"]
        w.at_time(out_a, r.disconnect)
        w.at_time(out_b, r.connect)
        if exc:
            dev_norm_excursion(w, *exc)
    return race([sim.RiderSpec("E1", identity=pki.device())], gun=gun,
                finish=fin, pki=pki, run=fin + 800, setup=setup,
                policy=pol).receipt("E1")


class TestFixRound7cBridgeAcrossTheGun(Base):
    """R148 clarified (d) (round-7b security review, HIGH). The
    predecessor's verified points all arrive before the gun (the relay
    goes quiet), the device keeps that session alive into the race, it is
    never closed, and the successor opens after the gun and joins by a
    bridge that coverage() credits. race_cover() ended the predecessor at
    its last arrival, so the ride stayed eligible with an in-race dev_norm
    excursion hidden. Bridged race time now belongs to the predecessor,
    and a lost session lives to the device-hold bound."""

    def test_R148d_hidden_dev_norm_excursion_is_not_eligible(self):
        rc = bridged_ride(190, 610, 200, 1500, exc=(205, 600),
                          pol=tight_policy())
        self.assertEqual([s["closure"] for s in rc["sessions"]],
                         [srv.V_NO_CLOSURE, "closed"])
        self.assertTrue(rc["calibration"]["sessions"][0]["race"])
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R148d_default_policy_is_not_eligible(self):
        rc = bridged_ride(190, 610, 200, 1500)
        self.assertFalse(rc["eligibility"]["eligible"])

    def test_R148d_nearly_the_whole_race_bridged_is_not_eligible(self):
        rc = bridged_ride(190, 1440, 200, 1500, exc=(205, 1400),
                          pol=tight_policy())
        self.assertFalse(rc["eligibility"]["eligible"])

    def test_R148d_verified_start_required_is_not_eligible(self):
        rc = bridged_ride(190, 610, 200, 1500, exc=(205, 600),
                          pol=tight_policy(require_verified_start=True))
        self.assertFalse(rc["eligibility"]["eligible"])

    def test_R148d_slot_pages_dropped_device_session_alive(self):
        """No outage: only slot 0's session pages are dropped uplink from
        10 s before the gun, keepalives still reach the device, which
        keeps that session alive into the race (the review's p51 B)."""
        pki = sim.make_pki()

        def drop0(p, t):
            return t >= 190 and p[0] == pv.PAGE_SESSION and \
                (p[1] >> 6) & 1 == 0
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                up={"tamper": dropper(drop0)})],
                 gun=200, finish=1500, pki=pki, run=2300,
                 setup=lambda w: dev_norm_excursion(w, 205, 480),
                 policy=tight_policy())
        rc = w.receipt("E1")
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertFalse(rc["origin"]["scored_power_verified"])

    def test_R148d_the_bridge_alone_reaches_the_race(self):
        """Lost at 80 s, so the device could hold that session only to
        about 400 s; the successor opens after the 700 s gun. Only the
        bridge reaches race time, and its race time is the
        predecessor's."""
        rc = bridged_ride(80, 760, 700, 1300)
        self.assertEqual([s["closure"] for s in rc["sessions"]],
                         [srv.V_NO_CLOSURE, "closed"])
        self.assertTrue(rc["calibration"]["sessions"][0]["race"])
        self.assertFalse(rc["eligibility"]["eligible"])

    def test_R148d_a_lost_session_lives_to_the_device_hold_bound(self):
        """No bridge: the device reboots in an outage from 180 s, so the
        successor starts a new chain. The lost session's points end
        before the 200 s gun, but the device could hold it ~300 s after
        its last confirmed accept: it covers race time."""
        pki = sim.make_pki()

        def setup(w):
            r = w.riders["E1"]
            w.at_time(180, r.disconnect)
            w.at_time(300, r.reboot)
            w.at_time(330, r.connect)
        rc = race([sim.RiderSpec("E1", identity=pki.device())], gun=200,
                  finish=1000, pki=pki, run=1800, setup=setup).receipt("E1")
        self.assertEqual(len(rc["chains"]), 2)
        self.assertEqual(rc["sessions"][0]["closure"], srv.V_NO_CLOSURE)
        self.assertTrue(rc["calibration"]["sessions"][0]["race"])
        self.assertFalse(rc["eligibility"]["eligible"])

    def test_R148d_control_lost_and_reopened_before_the_gun(self):
        rc = bridged_ride(80, 460, 700, 1200)
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])
        self.assertTrue(rc["origin"]["scored_power_verified"])

    def test_R148d_control_outage_inside_the_race(self):
        rc = bridged_ride(500, 920, 200, 1500)
        self.assertFalse(rc["eligibility"]["eligible"])


class TestFixRound7cLateClose(Base):
    """R148 clarified (f) (round-7b security LOW): a relay that recorded
    the signed close's frames off the air forwards them after the receipt
    went final. The receipt changed to eligible and SPV with no late
    mark; now the close is reported "late close" and lifts nothing."""

    def test_R148f_a_final_receipt_does_not_change(self):
        pki = sim.make_pki()
        held = []

        def tamper(line, t):
            p = rx_page(line)
            r = response(p) if p is not None else None
            if r is not None and r.kind == pv.KIND_CLOSE:
                held.append(line)
                return []
            return [line]
        w = sim.World([sim.RiderSpec("E1", identity=pki.device(),
                                     up={"tamper": tamper})], seed=1,
                      trust_ctx=pki.context())
        w.gun_at(200)
        w.finish_at("E1", 700)

        def deliver():
            st = w.entrant("E1")
            seq = st.rx_last_seq + 1
            for line in dict.fromkeys(held):
                obj = json.loads(line)
                obj["seq"] = seq
                seq += 1
                w.server.handle_line(w.riders["E1"].conn, json.dumps(obj),
                                     w.now)
        w.at_time(2200, deliver)
        w.run(2100)
        w.finish_feeds()
        before = w.receipt("E1")
        self.assertFalse(before["preliminary"])
        self.assertFalse(before["eligibility"]["eligible"])
        w.run(200)
        # R157 latched (review finding 4): the served receipt is the first
        # final one, word for word; the late close is held and judged, and
        # would not have made the ride eligible either.
        self.assertEqual(w.receipt("E1"), before)
        after = judged(w, "E1")
        self.assertEqual((after["eligibility"]["eligible"],
                          after["origin"]["scored_power_verified"],
                          after["preliminary"]), (False, False, False))
        self.assertEqual(after["sessions"][0]["closure"], "late close")
        self.assertIsNotNone(after["sessions"][0].get("late_close_at"))


class TestFixRound7cTwoSlotCloses(Base):
    """R148 clarified (g) (round-7b security MEDIUM, goal gate 3). With
    two slots the second close's RESEND named the first waiting slot;
    once that slot was released the device's NOT_HELD made the server
    give the close up for good, and R148 then cost an honest ride its
    eligibility (9 of 20 rides at 5-8 % loss). The RESEND now names the
    slot that holds that close, and no status gives a close fetch up
    before the device-hold bound. The seeds are the nine that failed."""

    SEEDS = ((0.05, 1), (0.05, 3), (0.05, 5), (0.05, 6), (0.05, 8),
             (0.05, 9), (0.08, 1), (0.08, 6), (0.08, 10))

    def test_R148g_honest_two_slot_rides_keep_both_closes(self):
        bad = []
        for lossp, lseed in self.SEEDS:
            pki = sim.make_pki()
            w = race([sim.RiderSpec("E1", identity=pki.device(),
                                    loss=sim.Loss(seed=lseed,
                                                  scattered=lossp))],
                     gun=200, finish=700, pki=pki, run=1400, seed=lseed,
                     setup=lambda w: w.server.request_sessions("E1", 2))
            rc = w.receipt("E1")
            closes = [c["close"] for c in rc["calibration"]["sessions"]]
            if not (rc["eligibility"]["eligible"] and all(closes) and
                    len(closes) == 2):
                bad.append((lossp, lseed, closes,
                            rc["eligibility"]["settings"]))
        self.assertEqual(bad, [])


class _FakeRace:
    def __init__(self, gun, finish):
        self.gun_us, self.end_us = gun * US, None
        self.lines, self.decisive = [], []
        self._finish = finish * US


def cover_judge(sessions, points, now_s, gun=200, finish=1000):
    """A judge over hand-made sessions and points (seconds), for
    race_cover() alone: `points` maps a session index to [(lo, hi,
    arrival)] (None for no placement)."""
    import types
    j = srv._Judge.__new__(srv._Judge)
    j.p = srv.RacePolicy()
    j.s = types.SimpleNamespace(race=_FakeRace(gun, finish))
    j.st = types.SimpleNamespace(sessions=sessions, finished=finish * US,
                                 rt_us=0)
    j.now = now_s * US

    def session_points(r):
        out = []
        for lo, hi, arr in points.get(r.index, []):
            q = srv.Point("cp", r.index, 0, 0, 0, 0, arr * US, None,
                          None if lo is None else lo * US,
                          None if hi is None else hi * US)
            out.append(q)
        return out
    j.session_points = session_points
    j.chains = lambda: []
    return j


def cover_session(index, created_s, closed=False, live=False,
                  last_confirm_s=None):
    import types
    vs = types.SimpleNamespace(
        opening=object(), close=object() if closed else None,
        state="active" if live else "ended", next_counter=5, confirmed=4,
        close_counter=None)
    return types.SimpleNamespace(
        index=index, vs=vs, created=created_s * US, opened_at=None,
        ended=None if live else "lost", last_confirm=None
        if last_confirm_s is None else last_confirm_s * US)


class TestFixRound7cCoverMutants(unittest.TestCase):
    """Conformance LOW (round-7b test gaps): race_cover()'s start, end,
    arrival fallback and live extension, each pinned (mutants M2, M3,
    M4, M4b, M20), and the (b) race filter (M11). Points carry
    placement offsets relative to device time 0, so a point's placement
    is its lo/hi directly."""

    def test_a_live_session_runs_to_now(self):
        """M2: points end before the gun; the session is still live."""
        r = cover_session(0, 100, live=True, last_confirm_s=150)
        j = cover_judge([r], {0: [(140, 150, 150)]}, now_s=300)
        self.assertEqual(j.race_cover(), {0: True})

    def test_a_closed_session_falls_back_to_arrivals(self):
        """M3: points with no placement; their arrival is in the race."""
        r = cover_session(0, 100, closed=True)
        j = cover_judge([r], {0: [(None, None, 150), (None, None, 500)]},
                        now_s=2000)
        self.assertEqual(j.race_cover(), {0: True})

    def test_start_is_the_earliest_placed_point(self):
        """M4, M20: created before the finish, but every verified point
        is placed after it: the closed session covers no race time."""
        r = cover_session(0, 900, closed=True)
        j = cover_judge([r], {0: [(1100, 1101, 1101), (1200, 1201, 1201)]},
                        now_s=2000)
        self.assertEqual(j.race_cover(), {0: False})

    def test_start_falls_back_to_creation(self):
        """M4b: no placed point; the session started at its creation
        (inside the race), never at now."""
        r = cover_session(0, 500, closed=True)
        j = cover_judge([r], {0: [(None, None, 600)]}, now_s=2000)
        self.assertEqual(j.race_cover(), {0: True})

    def test_closed_unknown_outside_the_race_costs_nothing(self):
        """M11: a closed session whose close reports dev_norm
        unavailable, under a dev_norm limit, makes the ride ineligible
        only when it covers race time."""
        def setup(w):
            r = w.riders["E1"]
            w.at_time(400, lambda: r.device.dev_norm(
                r.device_at(), pv.DEV_NORM_UNAVAILABLE))
            w.at_time(650, lambda: r.device.dev_norm(r.device_at(), 3))
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device())], gun=200,
                 finish=700, pki=pki, policy=tight_policy(), run=900,
                 setup=setup)
        from unittest import mock
        with mock.patch.object(srv._Judge, "race_cover",
                               lambda j: {0: False}):
            rc = w.receipt("E1")
        self.assertEqual(rc["calibration"]["sessions"][0]["eligibility"],
                         "unknown")
        self.assertNotIn("calibration unknown: dev_norm unavailable",
                         rc["eligibility"]["settings"])


class TestFixRound7cCloseBoundMutants(Base):
    """Conformance LOW (round-7b test gaps), the close bound and the (g)
    fetch: the due window ends at the bound even before the server has
    ended the session (receipts are pure functions of what it holds); a
    forged NOT_HELD never gives a close fetch up; the RESEND names the
    slot the close's own bytes carry."""

    def test_the_close_is_due_only_inside_the_bound(self):
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                up={"tamper": close_frames()})],
                 gun=200, finish=700, pki=pki, run=900)
        st = w.entrant("E1")
        r = st.sessions[0]
        self.assertIsNone(r.ended)
        _life, hold = srv.device_hold_bounds(r, w.server.p, st.rt_us)
        self.assertGreater(hold, w.now)
        for now, due in ((hold - US, True), (hold + US, False)):
            rc = srv._Judge(w.server, st, now).receipt()
            self.assertIs(rc["calibration"]["sessions"][0]["close_due"],
                          due)
            self.assertIs(rc["preliminary"], due)

    def test_a_forged_not_held_never_gives_a_close_fetch_up(self):
        """A nearby radio answers every RESEND for the close with an
        (unauthenticated) NOT_HELD status before the device's frames
        come; the relay also loses frame 5 of the close twice, so a
        second RESEND is needed (R97, R148 clarified g)."""
        from unittest import mock
        drop5 = dropper(lambda p, t: response(p) is not None and
                        response(p).kind == pv.KIND_CLOSE and
                        response(p).index == 5, limit=2)
        orig = srv.RaceServer._send

        def send(self, st, frame, req, idx, now):
            ok = orig(self, st, frame, req, idx, now)
            p = st.partials.get(getattr(req, "partial", None))
            if ok and req.purpose == "resend" and p is not None and \
                    p.kind == pv.KIND_CLOSE:
                self._status(st, pv.StatusFrame(
                    pv.STATUS_NOT_SUPPORTED, frame[2],
                    pv.DETAIL_NOT_HELD), now)
            return ok
        pki = sim.make_pki()
        with mock.patch.object(srv.RaceServer, "_send", send):
            w = race([sim.RiderSpec("E1", identity=pki.device(),
                                    up={"tamper": drop5})],
                     gun=200, finish=700, pki=pki, run=900)
        rc = w.receipt("E1")
        self.assertEqual(drop5.state["n"], 2)
        self.assertEqual(rc["sessions"][0]["closure"], "closed")
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])

    def test_the_resend_names_the_slot_the_close_carries(self):
        """Two slots, and the relay loses every status frame, so a wrong
        slot guess is never corrected by NOT_HELD: only the close's own
        session byte names the right slot."""
        def no_status(p, t):
            return p[0] == pv.PAGE_TRANSFER and \
                (p[1] >> 6) == pv.KIND_STATUS
        bad = []
        for lossp, lseed in TestFixRound7cTwoSlotCloses.SEEDS:
            pki = sim.make_pki()
            w = race([sim.RiderSpec("E1", identity=pki.device(),
                                    loss=sim.Loss(seed=lseed,
                                                  scattered=lossp),
                                    up={"tamper": dropper(no_status)})],
                     gun=200, finish=700, pki=pki, run=1400, seed=lseed,
                     setup=lambda w: w.server.request_sessions("E1", 2))
            closes = [c["close"] for c in
                      w.receipt("E1")["calibration"]["sessions"]]
            if closes != [True, True]:
                bad.append((lossp, lseed, closes))
        self.assertEqual(bad, [])

    @staticmethod
    def two_waiting():
        """A server and an entrant with two sessions waiting for their
        closes at once (slots 0 then 1), and a close partial."""
        import collections
        import types
        w = sim.World([sim.RiderSpec("E1")], seed=1)
        now = 5000 * US

        def sess(slot):
            vs = types.SimpleNamespace(slot=slot, close_counter=5,
                                       close=None, close_signed=False,
                                       next_counter=6, confirmed=4)
            return types.SimpleNamespace(vs=vs, late_close_at=None,
                                         last_confirm=now, opened_at=None,
                                         created=0)
        p = srv.Partial(pv.KIND_CLOSE, 0)
        req = types.SimpleNamespace(op=pv.OP_RESEND, purpose="resend",
                                    partial=(pv.KIND_CLOSE, 0))
        st = types.SimpleNamespace(
            sessions=[sess(0), sess(1)], partials={(pv.KIND_CLOSE, 0): p},
            requests_by_tid={3: req}, stats=collections.Counter(), rt_us=0)
        return w.server, st, p, now

    def test_the_close_slot_comes_from_its_session_byte(self):
        """Mutant M27: frame 9 byte 2 (close-object byte 54) is the
        slot; it wins over the oldest waiting slot."""
        server, st, p, _now = self.two_waiting()
        self.assertEqual(server._close_slot(st, p), 0)
        p.parts[9] = bytes([0, 0, 1, 0, 0, 0])
        self.assertEqual(server._close_slot(st, p), 1)

    def test_not_held_moves_the_guess_and_gives_nothing_up(self):
        """Mutant M28: with both slots waiting and the session byte not
        yet seen, NOT_HELD moves the guess to the other slot and never
        caps the fetch."""
        server, st, p, now = self.two_waiting()
        self.assertEqual(server._close_slot(st, p), 0)
        server._status(st, pv.StatusFrame(
            pv.STATUS_NOT_SUPPORTED, (pv.OP_RESEND << 4) | 3,
            pv.DETAIL_NOT_HELD), now)
        self.assertEqual(p.resends, 0)
        self.assertFalse(p.lost)
        self.assertEqual(server._close_slot(st, p), 1)


class TestR150DevNormByClass(Base):
    """R150: a dev_norm limit applies only to classes that carry dev_norm;
    for class 3 (time and distance), which always reports it unavailable,
    R148 clarified (b) does not apply. The ride is a trainer whose
    dev_norm is unavailable throughout; the class 3 case relabels its
    verified close (class 3, source 9), since the simulated carriage runs
    power classes only."""

    def ride(self):
        import gen_provenance_vectors as gv
        pki = sim.make_pki()
        return race([sim.RiderSpec(
            "E1", identity=pki.device(),
            state=lambda: gv.trainer_state(
                dev_norm=pv.DEV_NORM_UNAVAILABLE, dev_norm_threshold=0))],
            gun=200, finish=700, pki=pki, policy=tight_policy(), run=900)

    def test_R150_class_1_control_is_not_eligible(self):
        rc = self.ride().receipt("E1")
        self.assertEqual(rc["calibration"]["sessions"][0]["eligibility"],
                         "unknown")
        self.assertIn("calibration unknown: dev_norm unavailable",
                      rc["eligibility"]["settings"])
        self.assertFalse(rc["eligibility"]["eligible"])

    def test_R150_class_3_under_a_dev_norm_limit_stays_eligible(self):
        import dataclasses
        w = self.ride()
        vs = w.entrant("E1").sessions[0].vs
        stmt = vs.close.statement
        vs.close = dataclasses.replace(vs.close, statement=dataclasses.replace(
            stmt, manifest=dataclasses.replace(
                stmt.manifest, cls=pv.CLASS_TREADMILL, source=9,
                settings=dataclasses.replace(stmt.manifest.settings,
                                             cls=pv.CLASS_TREADMILL))))
        rc = w.receipt("E1")
        self.assertEqual(rc["calibration"]["sessions"][0]["eligibility"],
                         "eligible")
        self.assertEqual(rc["eligibility"]["settings"], [])
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])


# ── fix round 8 ────────────────────────────────────────────────────────────


def thin_ride(drop=None, infl=None, keep=(), pol=None, gun=200, fin=1500):
    """Gun 200 s, finish 1500 s. `drop`: (a, b) seconds in which every
    checkpoint page is dropped uplink except inside the `keep` spans (the
    echoes, the final page and the signed close pass); `infl`: the
    rider's own relay scales the scored power (factor, a, b)."""
    pki = sim.make_pki()
    up = {}
    if drop is not None:
        up = {"tamper": dropper(
            lambda p, t: drop[0] <= t < drop[1] and
            p[0] == pv.PAGE_SESSION and not p[1] & 0x80 and
            not any(a <= t < b for a, b in keep))}
    legacy = {"tamper": inflate(*infl)} if infl else {}
    return race([sim.RiderSpec("E1", identity=pki.device(), up=up,
                               legacy=legacy)], gun=gun, finish=fin,
                pki=pki, run=fin + 800, policy=pol).receipt("E1")


def leave_rejoin_ride(leave, back, infl=None, gun=200, fin=1500, pol=None,
                      exc=None):
    """The entrant leaves at `leave` (its session closes properly, the
    signed close verifies) and rejoins at `back`: in between the device
    runs with no session; the successor joins the chain through a
    bridge."""
    pki = sim.make_pki()

    def setup(w):
        w.at_time(leave, lambda: w.server.close_entrant("E1", w.now))
        w.at_time(back, lambda: w.server.rejoin("E1", w.now))
        if exc:
            dev_norm_excursion(w, *exc)
    legacy = {"tamper": inflate(*infl)} if infl else {}
    return race([sim.RiderSpec("E1", identity=pki.device(), legacy=legacy)],
                gun=gun, finish=fin, pki=pki, run=fin + 800, setup=setup,
                policy=pol).receipt("E1")


class TestFixRound8ThinRaceEvidence(Base):
    """R154 (round-7c security HIGH F1 and MEDIUM F2). With every race
    checkpoint dropped uplink and the session closed properly, no window
    was judged (fewer than two race points) and the ride was eligible at
    three times its verified energy; a closed predecessor's bridge
    credited race time in which the device held no session at all. Both
    are now "race not covered" (not eligible), and a straddle mismatch is
    an eligibility reason."""

    def test_R154_every_race_checkpoint_dropped_x3_is_not_eligible(self):
        rc = thin_ride(drop=(180, 1600), infl=(3.0, 210, 1490))
        self.assertEqual({b["verdict"] for b in rc["boundaries"]},
                         {srv.V_MISMATCH})
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertEqual(rc["eligibility"]["race"], ["race not covered"])
        self.assertIn("straddle mismatch at the start line",
                      rc["eligibility"]["energy"])
        self.assertIn("straddle mismatch at the finish line",
                      rc["eligibility"]["energy"])
        self.assertTrue(rc["coverage"]["thin_chains"])
        self.assertIn("race not covered",
                      rc["origin"]["not_scored_power_verified"])

    def test_R154_one_race_point_is_not_eligible(self):
        rc = thin_ride(drop=(180, 1600), keep=((800, 815),),
                       infl=(3.0, 210, 1490))
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertEqual(rc["eligibility"]["race"], ["race not covered"])

    def test_R154_thin_evidence_fails_closed_without_inflation(self):
        """No straddle mismatch at all (both are "resolution not met"):
        the thin evidence alone makes the ride not eligible."""
        rc = thin_ride(drop=(180, 1600))
        self.assertNotIn(srv.V_MISMATCH,
                         {b["verdict"] for b in rc["boundaries"]})
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertEqual(rc["eligibility"]["race"], ["race not covered"])

    def test_R154_control_two_race_points_are_judged(self):
        rc = thin_ride(drop=(180, 1600), keep=((800, 831),),
                       infl=(3.0, 210, 1490))
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertEqual(rc["coverage"]["thin_chains"], [])
        self.assertTrue(rc["windows"])

    def test_R154_900_s_with_no_session_is_not_eligible(self):
        rc = leave_rejoin_ride(500, 1400)
        self.assertEqual([c["close"] for c in rc["calibration"]["sessions"]],
                         [True, True])
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertIn("race not covered", rc["eligibility"]["race"])
        self.assertGreaterEqual(rc["coverage"]["session_not_covered_s"],
                                srv.RacePolicy().eligibility_threshold_s)

    def test_R154_a_hidden_excursion_with_no_session_is_not_eligible(self):
        rc = leave_rejoin_ride(500, 1400, exc=(520, 1380),
                               pol=tight_policy())
        self.assertEqual([c["range"] for c in rc["calibration"]["sessions"]],
                         [[3, 3], [3, 3]])
        self.assertFalse(rc["eligibility"]["eligible"])

    def test_R154_left_in_the_pen_rejoined_at_the_end_x3(self):
        rc = leave_rejoin_ride(190, 1460, infl=(3.0, 210, 1440))
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertEqual(rc["eligibility"]["race"], ["race not covered"])

    def test_R154_control_a_short_gap_stays_eligible(self):
        """Below the absolute coverage threshold the gap costs nothing."""
        rc = leave_rejoin_ride(500, 720)
        self.assertLess(rc["coverage"]["session_not_covered_s"],
                        srv.RacePolicy().eligibility_threshold_s)
        self.assertEqual(rc["eligibility"]["race"], [])
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])


def recorded_close(store):
    """The signed close reassembled from recorded transfer frames
    {(kind, toggle, index): data}."""
    kind, toggle = next(iter(store))[:2]
    parts = {i: d for (k, t, i), d in store.items()
             if (k, t) == (kind, toggle)}
    return pv.join_object([pv.ResponseFrame(kind, toggle, i, parts[i])
                           for i in sorted(parts)])[3]


def close_recorder():
    """An uplink tamper that drops every close transfer frame and records
    it as {(kind, toggle, index): data}."""
    store = {}

    def tamper(line, t):
        p = rx_page(line)
        r = response(p) if p is not None else None
        if r is not None and r.kind == pv.KIND_CLOSE:
            store.setdefault((r.kind, r.toggle, r.index), r.data)
            return []
        return [line]
    tamper.store = store
    return tamper


class TestFixRound8CloseAttribution(Base):
    """R156 (round-7c conformance H1 / security finding 6, a regression of
    round 7c): _on_close took a slot's newer close as the stale lost
    session's "late close", so the honest successor lost eligibility. A
    close is now attributed only once its signature verifies against that
    session's opening hash; a late close likewise (conformance M1)."""

    def test_R156_slot_reuse_after_a_lost_close(self):
        pki = sim.make_pki()

        def setup(w):
            w.at_time(200, lambda: w.server.close_entrant("E1", w.now))
            w.at_time(1150, lambda: w.server.rejoin("E1", w.now))
        w = race([sim.RiderSpec("E1", identity=pki.device(), up={
            "tamper": lambda line, t: [] if 195 <= t < 1100 else [line]})],
            gun=1400, finish=1900, pki=pki, run=2800, setup=setup)
        rc = w.receipt("E1")
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])
        self.assertEqual(rc["sessions"][-1]["closure"], "closed")

    def test_R156_a_pen_close_lost_costs_the_successor_nothing(self):
        pki = sim.make_pki()
        drop = dropper(lambda p, t: t < 1200 and response(p) is not None
                       and response(p).kind == pv.KIND_CLOSE)

        def setup(w):
            w.at_time(120, lambda: w.server.close_entrant("E1", w.now))
            w.at_time(1300, lambda: w.server.rejoin("E1", w.now))
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                up={"tamper": drop})],
                 gun=1500, finish=2000, pki=pki, run=2800, setup=setup)
        st = w.entrant("E1")
        rc = w.receipt("E1")
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])
        self.assertIsNone(st.sessions[0].late_close_at)
        self.assertIsNotNone(st.sessions[1].vs.close)

    def test_R156_a_forged_late_close_is_not_recorded(self):
        pki = sim.make_pki()
        rec = close_recorder()
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                up={"tamper": rec})],
                 gun=200, finish=700, pki=pki, run=2200)
        st = w.entrant("E1")
        r = st.sessions[0]
        self.assertIsNone(r.vs.close)
        self.assertGreater(w.now, srv.bound_of(srv.device_hold_bounds(
            r, w.server.p, st.rt_us)))
        obj = bytearray(recorded_close(rec.store))
        obj[60] ^= 0x01
        key = (pv.KIND_CLOSE, next(iter(rec.store))[1])
        w.server._on_close(st, bytes(obj), w.now, key)
        self.assertIsNone(r.late_close_at)
        self.assertEqual(st.stats.get("close_late", 0), 0)
        # Past the bound a bad object is not fetched again.
        self.assertEqual(st.stats.get("close_refetched", 0), 0)
        self.assertNotIn(key, st.partials)
        w.server._on_close(st, recorded_close(rec.store), w.now)
        self.assertIsNotNone(r.late_close_at)
        self.assertIsNone(r.vs.close)
        self.assertEqual(w.receipt("E1")["sessions"][0]["closure"],
                         "late close")

    def test_R156_a_close_is_attributed_by_its_signature(self):
        """Two sessions of one slot waiting at once (unit): a stale one,
        first in the list and past its bound, whose opening hash does not
        verify the close, takes nothing; the close goes to its own
        session."""
        import copy
        pki = sim.make_pki()
        rec = close_recorder()
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                up={"tamper": rec})],
                 gun=200, finish=700, pki=pki, run=760)
        st = w.entrant("E1")
        r = st.sessions[0]
        self.assertIsNone(r.vs.close)
        obj = recorded_close(rec.store)
        self.assertTrue(w.server._close_signed_for(r, obj))
        # Inside the bound a forged object is discarded and refetched.
        key = (pv.KIND_CLOSE, next(iter(rec.store))[1])
        bad = bytearray(obj)
        bad[60] ^= 0x01
        w.server._on_close(st, bytes(bad), w.now, key)
        self.assertIsNone(r.vs.close)
        self.assertEqual(st.stats.get("close_refetched", 0), 1)
        self.assertEqual(st.partials[key].parts, {})
        stale = copy.copy(r)
        stale.vs = copy.copy(r.vs)
        stale.vs.open_hash = bytes(32)
        stale.latched = (0, 0)              # past its bound
        st.sessions.insert(0, stale)
        self.assertFalse(w.server._close_signed_for(stale, obj))
        w.server._on_close(st, obj, w.now)
        self.assertIsNone(stale.late_close_at)
        self.assertEqual(st.stats.get("close_late", 0), 0)
        self.assertIsNotNone(r.vs.close)


class TestFixRound8CloseFetch(Base):
    """R156 (round-7c security F3, conformance L2/L3): one forged close
    frame cost an honest ride its close. A frame 9 with the slot bit
    flipped pinned every RESEND on the wrong slot (endless NOT_HELD); a
    forged other frame completed the object, its signature failed and
    nothing was fetched again. NOT_HELD now names the other waiting slot,
    a bad object is refetched inside the bound, and no status shortens the
    RESEND pacing. Clustered loss past the RESEND cap and the object
    timeout keeps the fetch alive inside the bound (R148 g)."""

    @staticmethod
    def forge(index, byte, bit):
        """One forged copy of close frame `index` (byte `byte` xor `bit`)
        added after the genuine one, rx sequence numbers kept rising."""
        state = {"n": 0, "off": 0}

        def tamper(line, t):
            try:
                obj = json.loads(line)
            except ValueError:
                return [line]
            if obj.get("rec") != "rx":
                return [line]
            obj["seq"] += state["off"]
            line = json.dumps(obj)
            r = response(bytes.fromhex(obj["p"]))
            if r is None or r.kind != pv.KIND_CLOSE or state["n"] or \
                    r.index != index:
                return [line]
            d = bytearray(r.data)
            d[byte] ^= bit
            state["n"] += 1
            state["off"] += 1
            o = dict(obj)
            o["seq"] += 1
            o["p"] = pv.ResponseFrame(r.kind, r.toggle, index,
                                      bytes(d)).encode().hex()
            return [line, json.dumps(o)]
        tamper.state = state
        return tamper

    def forged_ride(self, index, byte, bit, slots):
        pki = sim.make_pki()
        tam = self.forge(index, byte, bit)
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                up={"tamper": tam})],
                 gun=200, finish=700, pki=pki, run=1500,
                 setup=(lambda w: w.server.request_sessions("E1", 2))
                 if slots == 2 else None)
        self.assertEqual(tam.state["n"], 1)
        return w.receipt("E1")

    def test_R156_a_forged_frame_9_slot_bit_one_slot(self):
        rc = self.forged_ride(9, 2, 1, 1)
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])

    def test_R156_a_forged_frame_9_slot_bit_two_slots(self):
        rc = self.forged_ride(9, 2, 1, 2)
        self.assertEqual([c["close"] for c in
                          rc["calibration"]["sessions"]], [True, True])
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])

    def test_R156_a_forged_other_frame_is_refetched_one_slot(self):
        rc = self.forged_ride(3, 5, 0x10, 1)
        self.assertGreaterEqual(rc["counts"].get("close_refetched", 0), 1)
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])

    def test_R156_a_forged_other_frame_is_refetched_two_slots(self):
        rc = self.forged_ride(3, 5, 0x10, 2)
        self.assertEqual([c["close"] for c in
                          rc["calibration"]["sessions"]], [True, True])
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])

    def test_R156_not_held_names_the_other_slot_over_frame_9(self):
        server, st, p, now = TestFixRound7cCloseBoundMutants.two_waiting()
        p.parts[9] = bytes([0, 0, 1, 0, 0, 0])
        self.assertEqual(server._close_slot(st, p, now), 1)
        st.requests_by_tid[3].resend_slot = 1
        server._status(st, pv.StatusFrame(
            pv.STATUS_NOT_SUPPORTED, (pv.OP_RESEND << 4) | 3,
            pv.DETAIL_NOT_HELD), now)
        self.assertEqual(server._close_slot(st, p, now), 0)
        # Both slots refused: the order starts again from frame 9's slot,
        # and a further NOT_HELD moves it on again.
        st.requests_by_tid[3].resend_slot = 0
        server._status(st, pv.StatusFrame(
            pv.STATUS_NOT_SUPPORTED, (pv.OP_RESEND << 4) | 3,
            pv.DETAIL_NOT_HELD), now)
        self.assertEqual(server._close_slot(st, p, now), 1)
        st.requests_by_tid[3].resend_slot = 1
        server._status(st, pv.StatusFrame(
            pv.STATUS_NOT_SUPPORTED, (pv.OP_RESEND << 4) | 3,
            pv.DETAIL_NOT_HELD), now)
        self.assertEqual(server._close_slot(st, p, now), 0)

    def test_R156_frame_9_never_names_a_slot_not_waiting(self):
        """One slot waiting: frame 9's (unauthenticated) session byte
        naming the other slot is ignored."""
        server, st, p, now = TestFixRound7cCloseBoundMutants.two_waiting()
        st.sessions[1].late_close_at = now
        p.parts[9] = bytes([0, 0, 1, 0, 0, 0])
        self.assertEqual(server._close_slot(st, p, now), 0)

    def test_R156_a_status_never_shortens_the_resend_pacing(self):
        server, st, p, now = TestFixRound7cCloseBoundMutants.two_waiting()
        p.last_resend = now - US
        server._status(st, pv.StatusFrame(
            pv.STATUS_NOT_SUPPORTED, (pv.OP_RESEND << 4) | 3,
            pv.DETAIL_NOT_HELD), now)
        self.assertEqual(p.last_resend, now - US)
        self.assertEqual(p.resends, 0)

    def test_R156_late_and_past_bound_sessions_are_not_waiting(self):
        """Mutants M17, M26: a session whose close arrived late, or whose
        bound has passed, is no longer waiting and holds no close fetch
        open."""
        server, st, p, now = TestFixRound7cCloseBoundMutants.two_waiting()
        self.assertEqual(server._close_waiting(st, now), [0, 1])
        st.sessions[0].late_close_at = now
        self.assertEqual(server._close_waiting(st, now), [1])
        st.sessions[1].late_close_at = now
        self.assertEqual(server._close_waiting(st, now), [])
        self.assertFalse(server._close_fetch_open(st, now))
        st.sessions[1].late_close_at = None
        self.assertTrue(server._close_fetch_open(st, now))
        st.sessions[1].last_confirm = now - 3000 * US
        self.assertEqual(server._close_waiting(st, now), [])
        self.assertFalse(server._close_fetch_open(st, now))

    def test_R148g_a_close_fetch_outlasts_the_cap_and_the_timeout(self):
        """Clustered loss takes all but the first and last close frames
        for 160 s, longer than object_timeout_s. With R159 pacing, four
        RESENDs recover the close within the device-hold bound."""
        pki = sim.make_pki()
        drop = dropper(lambda p, t: 700 <= t < 860 and
                       response(p) is not None and
                       response(p).kind == pv.KIND_CLOSE and
                       response(p).index not in (0, 21))
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                up={"tamper": drop})],
                 gun=200, finish=700, pki=pki, run=1300,
                 policy=srv.RacePolicy(close_resend_cap=2))
        st = w.entrant("E1")
        self.assertEqual(st.stats["resends"], 4)
        rc = w.receipt("E1")
        self.assertEqual(rc["sessions"][0]["closure"], "closed")
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])


class _Blackout:
    """A loss model: the ANT link is dead from a to b seconds."""

    def __init__(self, a, b):
        self.a, self.b = a, b

    def lost(self, t):
        return self.a <= t < self.b


def reboot_ride(kind, gun, at=100, **spec):
    """The trainer power-cycled at `at` s (default 100 s, in the pen;
    `reboot`), or its ANT link dead from 100 s to 460 s with no reboot
    (`rf`). `spec` goes to the RiderSpec (up=, ppm=)."""
    pki = sim.make_pki()
    kw = {"loss": _Blackout(100, 460)} if kind == "rf" else {}
    kw.update(spec)

    def setup(w):
        if kind == "reboot":
            w.at_time(at, w.riders["E1"].reboot)
    return race([sim.RiderSpec("E1", identity=pki.device(), **kw)],
                gun=gun, finish=gun + 500, pki=pki, run=gun + 1200,
                setup=setup)


def rebooted(w):
    """(entrant, the first session, the first session of a later boot)."""
    st = w.entrant("E1")
    old = st.sessions[0]
    new = next((r for r in st.sessions if r.vs.opening is not None and
                r.vs.opening.manifest.boot_counter >
                old.vs.opening.manifest.boot_counter), None)
    assert new is not None, ("no session of a later boot opened",
                             [(r.index, r.ended) for r in st.sessions])
    return st, old, new


def at_us(t_s):
    """The server time of simulated second `t_s` (the true reboot instant
    of reboot_ride(at=t_s))."""
    return sim.server_us(sim.counts(t_s))


class TestFixRound8Reboot(Base):
    """R155 (round-7c security F4): a verified opening under the same key
    with a higher boot counter ends the earlier boot's sessions at that
    opening, so an honest power-cycle in the pen costs nothing (it cost
    eligibility for about 35 minutes)."""

    def test_R155_power_cycled_500_s_before_the_gun(self):
        w = reboot_ride("reboot", 600)
        rc = w.receipt("E1")
        self.assertEqual(len(rc["reboots"]), 1)
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])
        st, old, new = rebooted(w)
        # R185: capped at the later boot's latest start, which is no
        # earlier than the true reboot and before the later creation.
        self.assertLessEqual(at_us(100), old.reboot_end)
        self.assertEqual(old.reboot_end, new.boot_hi)
        self.assertLess(new.boot_hi, new.created)
        self.assertLessEqual(srv.device_hold_bounds(
            old, w.server.p, st.rt_us)[0], new.boot_hi)

    def test_R155_reboot_into_a_blocklisted_build_is_ineligible(self):
        """12.2.4: the firmware is checked at every statement, so a reboot
        under the same key into a blocklisted build loses eligibility,
        though the first opening named an allowed build (reviewer
        2026-12-05)."""
        import dataclasses
        bad = srv.pv.FirmwareId(1, 4, 0, 1, 0x0BAD0BAD)
        pki = sim.make_pki(firmware_blocklist=(bad.encode(),))

        def setup(w):
            def reboot_bad():
                r = w.riders["E1"]
                r.identity = dataclasses.replace(r.identity, firmware=bad)
                r.reboot()
            w.at_time(100, reboot_bad)
        w = race([sim.RiderSpec("E1", identity=pki.device())],
                 gun=600, finish=1100, pki=pki, run=1800, setup=setup)
        rc = w.receipt("E1")
        self.assertEqual(len(rc["reboots"]), 1)
        self.assertFalse(rc["eligibility"]["eligible"], rc["eligibility"])
        st, old, new = rebooted(w)
        rows = [f for f in rc["settings"]["fields"]
                if f["field"] == "firmware"]
        self.assertEqual(len(rows), 1, rc["settings"]["fields"])
        self.assertEqual(rows[0]["value"], bad.encode().hex())
        self.assertIn(new.index, rows[0]["sessions"])
        self.assertNotIn(old.index, rows[0]["sessions"])

    def test_R155_power_cycled_1400_s_before_the_gun(self):
        rc = reboot_ride("reboot", 1500).receipt("E1")
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])

    def test_R155_an_rf_dropout_without_a_reboot_keeps_the_life_bound(self):
        """No later boot opened, so nothing proves the session over: its
        life bound stands (the accepted cost of an RF-only pen dropout);
        a gun past that bound costs nothing."""
        w = reboot_ride("rf", 1500)
        self.assertIsNone(w.entrant("E1").sessions[0].reboot_end)
        self.assertFalse(w.receipt("E1")["eligibility"]["eligible"])
        rc = reboot_ride("rf", 2300).receipt("E1")
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])

    def test_R155_only_an_earlier_session_of_a_lower_boot_ends(self):
        import types
        from unittest import mock

        def sess(boot, created, boot_hi=None, fp=b"k"):
            m = types.SimpleNamespace(boot_counter=boot)
            vs = types.SimpleNamespace(
                opening=types.SimpleNamespace(manifest=m),
                cert=types.SimpleNamespace(public_key=fp),
                checkpoints=[], final=None, c64_per_tick=128,
                mapping=srv.ver.TimeMapping(500))
            return types.SimpleNamespace(
                vs=vs, created=created * US, reboot_end=None, statements=[],
                index=boot, boot_hi=None if boot_hi is None else boot_hi * US)
        # a: an earlier boot; b, c: the later boot, b's boot_hi below its
        # creation (R185: the cap is boot_hi, never creation, and the
        # minimum over later boots); d: another key; e: a lower boot
        # created after every cap (never ended by them).
        a, b, c, d, e = sess(3, 10, 8), sess(4, 50, 40), sess(4, 60, 55), \
            sess(2, 5, 4, fp=b"other"), sess(1, 80, 70)
        st = types.SimpleNamespace(sessions=[a, b, c, d, e])
        with mock.patch.object(pv, "key_fingerprint", lambda k: k):
            for x in (c, b, d, e):
                srv.RaceServer._reboot_ends(st, x)
        self.assertEqual(a.reboot_end, 40 * US)
        self.assertEqual((b.reboot_end, c.reboot_end, d.reboot_end,
                          e.reboot_end), (None, None, None, None))
        # The in-flight inversion: the device rebooted while the later
        # boot's open request (created at 90) was in flight, so the earlier
        # boot's session created at 100 still ends, at the later boot_hi,
        # whichever opening verifies last.
        for order in ((0, 1), (1, 0)):
            p, q = sess(6, 100, 95), sess(7, 90, 120)
            st = types.SimpleNamespace(sessions=[p, q])
            with mock.patch.object(pv, "key_fingerprint", lambda k: k):
                srv.RaceServer._reboot_ends(st, (p, q)[order[0]])
            self.assertEqual((p.reboot_end, q.reboot_end), (120 * US, None),
                             order)
        # A lower boot created after the cap is never ended by it.
        p, q = sess(6, 130, 125), sess(7, 90, 120)
        st = types.SimpleNamespace(sessions=[p, q])
        with mock.patch.object(pv, "key_fingerprint", lambda k: k):
            srv.RaceServer._reboot_ends(st, q)
        self.assertIsNone(p.reboot_end)

    def test_R185_an_earlier_boot_alive_after_the_cap_is_not_capped(self):
        """A verified point of the earlier boot placed after a later boot's
        boot_hi means two devices under one key (R111), not a reboot: that
        cap is not applied; a later cap the point does not pass still is."""
        import types
        from unittest import mock

        def sess(boot, created, boot_hi=None):
            m = types.SimpleNamespace(boot_counter=boot)
            vs = types.SimpleNamespace(
                opening=types.SimpleNamespace(manifest=m),
                cert=types.SimpleNamespace(public_key=b"k"),
                checkpoints=[], final=None, c64_per_tick=128,
                mapping=srv.ver.TimeMapping(500))
            return types.SimpleNamespace(
                vs=vs, created=created * US, reboot_end=None, statements=[],
                index=boot, boot_hi=None if boot_hi is None else boot_hi * US)
        old = sess(3, 10)
        # A checkpoint at device tick 50 (100 s), offset at least 0 at its
        # arrival: the device certainly ran at 100 s.
        old.vs.checkpoints.append(types.SimpleNamespace(tick=50,
                                                        arrival=101 * US))
        old.vs.mapping.add_lower(0, 101 * US)
        self.assertEqual(srv.proven_alive(old), 100 * US)
        clone = sess(4, 50, 60)
        with mock.patch.object(pv, "key_fingerprint", lambda k: k):
            srv.RaceServer._reboot_ends(
                types.SimpleNamespace(sessions=[old, clone]), clone)
            self.assertIsNone(old.reboot_end)
            later = sess(5, 110, 120)
            srv.RaceServer._reboot_ends(
                types.SimpleNamespace(sessions=[old, clone, later]), later)
        self.assertEqual(old.reboot_end, 120 * US)

    def stub(self, boot, created, boot_hi=None):
        import types
        m = types.SimpleNamespace(boot_counter=boot)
        vs = types.SimpleNamespace(
            opening=types.SimpleNamespace(manifest=m),
            cert=types.SimpleNamespace(public_key=b"k"),
            checkpoints=[], final=None, c64_per_tick=128, clock_fault=False,
            mapping=srv.ver.TimeMapping(500))
        return types.SimpleNamespace(
            vs=vs, created=created * US, reboot_end=None, statements=[],
            index=boot, ended=None,
            boot_hi=None if boot_hi is None else boot_hi * US)

    def alive_at_100_s(self, r):
        import types
        r.vs.checkpoints.append(types.SimpleNamespace(tick=50,
                                                      arrival=101 * US))
        r.vs.mapping.add_lower(0, 101 * US)

    def test_R185_a_faulted_clock_proves_nothing_alive(self):
        """A point placed on a mapping out of policy is no proof that the
        earlier boot ran past the cap: the cap applies."""
        import types
        from unittest import mock
        for fault in ("verdict", "empty"):
            with self.subTest(fault=fault):
                old, later = self.stub(3, 10), self.stub(4, 50, 60)
                self.alive_at_100_s(old)
                if fault == "verdict":
                    old.vs.clock_fault = True
                else:
                    old.vs.mapping.empty = True
                self.assertIsNone(srv.proven_alive(old))
                with mock.patch.object(pv, "key_fingerprint", lambda k: k):
                    srv.RaceServer._reboot_ends(
                        types.SimpleNamespace(sessions=[old, later]), later)
                self.assertEqual(old.reboot_end, 60 * US)

    def test_R185_any_session_of_the_earlier_boot_proves_it_alive(self):
        """A later session of the same boot (created after the cap, so not
        capped itself) proves the boot ran past the cap; when it gains that
        point after the cap was applied, the next poll withdraws it."""
        import types
        from unittest import mock
        old, sib, later = self.stub(3, 10), self.stub(3, 70), \
            self.stub(4, 50, 60)
        st = self.stub_entrant(old, sib, later)
        with mock.patch.object(pv, "key_fingerprint", lambda k: k):
            self.caps(st)
            self.assertEqual(old.reboot_end, 60 * US)
            self.alive_at_100_s(sib)                 # sib's point verifies
            self.caps(st)
        self.assertIsNone(old.reboot_end)

    def stub_entrant(self, *sessions):
        import types
        return types.SimpleNamespace(sessions=list(sessions), rt_us=0,
                                     note=lambda *a: None, final_at=None)

    def caps(self, st):
        """The poll's cap step (_caps) on stub sessions."""
        import types
        server = types.SimpleNamespace(
            p=srv.RacePolicy(), _reboot_ends=srv.RaceServer._reboot_ends)
        srv.RaceServer._caps(server, st, 200 * US)

    def test_R185_a_cap_returns_when_the_proving_clock_faults(self):
        from unittest import mock
        old, sib, later = self.stub(3, 10), self.stub(3, 70), \
            self.stub(4, 50, 60)
        self.alive_at_100_s(sib)
        st = self.stub_entrant(old, sib, later)
        with mock.patch.object(pv, "key_fingerprint", lambda k: k):
            self.caps(st)
            self.assertIsNone(old.reboot_end)
            sib.vs.clock_fault = True
            self.caps(st)
        self.assertEqual(old.reboot_end, 60 * US)

    def test_R185_a_tighter_mapping_withdraws_a_cap_with_no_new_point(self):
        """An echo raising the lower offset bound places the same point
        later, past the cap: withdrawn with no new point."""
        import types
        from unittest import mock
        old, later = self.stub(3, 10), self.stub(4, 50, 60)
        old.vs.checkpoints.append(types.SimpleNamespace(tick=50,
                                                        arrival=101 * US))
        old.vs.mapping.add_lower(-50 * US, 101 * US)      # placed at 50 s
        st = self.stub_entrant(old, later)
        with mock.patch.object(pv, "key_fingerprint", lambda k: k):
            self.caps(st)
            self.assertEqual(old.reboot_end, 60 * US)
            old.vs.mapping.add_lower(0, 101 * US)         # now at 100 s
            self.caps(st)
        self.assertIsNone(old.reboot_end)

    def test_R185_points_after_a_reverify_count(self):
        """A session whose verifier session is rebuilt (re-verified under
        a fetched certificate) proves alive from the new one's points."""
        from unittest import mock
        old, sib, later = self.stub(3, 10), self.stub(3, 70), \
            self.stub(4, 50, 60)
        st = self.stub_entrant(old, sib, later)
        with mock.patch.object(pv, "key_fingerprint", lambda k: k):
            self.caps(st)
            self.assertEqual(old.reboot_end, 60 * US)
            fresh = self.stub(3, 70)
            self.alive_at_100_s(fresh)
            sib.vs = fresh.vs                      # the rebuilt session
            self.caps(st)
        self.assertIsNone(old.reboot_end)

    def test_R185_a_min_cap_withdrawn_while_a_later_cap_stands(self):
        """The earliest cap ended the session as rebooted; it is withdrawn
        while a later cap stands that no longer ends it (past its uncapped
        bound): relabelled."""
        from unittest import mock
        old, l1, l2 = self.stub(3, 10), self.stub(4, 50, 60), \
            self.stub(5, 110, 120)
        old.latched = (100 * US, None)
        st = self.stub_entrant(old, l1, l2)
        with mock.patch.object(pv, "key_fingerprint", lambda k: k):
            self.caps(st)
            self.assertEqual(old.reboot_end, 60 * US)
            old.ended = "lost: the device rebooted"
            l1.vs.clock_fault = True
            self.caps(st)
        self.assertEqual(old.reboot_end, 120 * US)
        self.assertEqual(old.ended, "lost: reboot cap withdrawn")

    def test_R185_a_later_boot_whose_clock_faults_withdraws_its_cap(self):
        """boot_hi trusts the drift bound: once the later boot's mapping is
        out of policy its cap is withdrawn and the earlier session's
        uncapped (latched) bound comes back."""
        w = reboot_ride("reboot", 700, at=500)
        st, old, new = rebooted(w)
        self.assertEqual(old.reboot_end, new.boot_hi)       # precondition
        uncapped = srv.uncapped_hold_bounds(old, w.server.p, st.rt_us)
        self.assertGreater(uncapped[0], old.reboot_end)
        new.vs.verdicts.append((w.now, srv.ver.VERDICT_CLOCK, "test"))
        self.assertIsNone(new.vs.boot_hi())
        w.server._poll_entrant(st, w.now)
        self.assertIsNone(old.reboot_end)
        self.assertEqual(srv.device_hold_bounds(old, w.server.p, st.rt_us),
                         uncapped)

    def test_R185_a_final_receipt_never_changes(self):
        """R157: a reboot proof that verifies after the receipt went final
        changes nothing (here it would have made the ride eligible)."""
        w = reboot_ride("reboot", 700, at=500)
        st, old, new = rebooted(w)
        cap = old.reboot_end
        old.reboot_end = None          # as if the later opening had not
        rc = w.receipt("E1")           # verified yet when this was served
        self.assertFalse(rc["preliminary"])                 # precondition
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertIsNotNone(st.final_at)
        w.server._reboot_ends(st, new, w.now)    # it verifies now
        self.assertIsNone(old.reboot_end)
        self.assertEqual(w.receipt("E1"), rc)
        self.assertTrue(any(n[1].startswith("reboot cap not applied")
                            for n in st.notes))
        old.reboot_end = cap            # the same cap before final: eligible
        self.assertTrue(judged(w, "E1")["eligibility"]["eligible"])
        self.assertEqual(w.receipt("E1"), rc)       # R157: latched

    def stale_cert_open(self):
        """An open whose genuine opening statement was refused under a
        stale kept certificate, the fetch of the right one still running:
        (world, entrant, session, the object, its first arrival)."""
        pki = sim.make_pki()
        d = pv.p256.generate_private_key()
        stale = pki.device(device_d=d, serial=1)
        spec = sim.RiderSpec("E1", identity=pki.device(device_d=d, serial=2),
                             kept_cert=True)
        w = sim.World([spec], seed=3, trust_ctx=pki.context())
        st = w.entrant("E1")
        st.cert = pv.Certificate.decode(stale.cert_bytes)
        st.cert_bytes = stale.cert_bytes
        while not any(n[1].startswith("opening statement refused")
                      for n in st.notes):
            self.assertLess(w.T, sim.counts(300))
            w.run(0.25)
        r = next(x for x in st.sessions if x.opening_obj is not None)
        obj, first = r.opening_obj, r.opening_arrival
        w.run(1)
        self.assertEqual(r.vs.state, "opening")             # precondition
        return w, st, r, obj, first

    def test_R185_a_forged_or_replayed_opening_keeps_the_first_arrival(self):
        """The open keeps the first object offered (none has passed the
        cheap check), at its first arrival; a forged object or a replay
        offered while the certificate is fetched moves neither, so the
        re-verification and boot_hi use the genuine object at its first
        arrival."""
        w, st, r, obj, first = self.stale_cert_open()
        forged = bytearray(obj)
        forged[-1] ^= 1
        forged = bytes(forged)
        at = w.now
        w.server._on_opening(st, forged, at)
        w.server._on_opening(st, obj, at)
        w.server._on_opening(st, forged, at + US)
        self.assertEqual((r.opening_obj, r.opening_arrival), (obj, first))
        self.assertEqual([(e[0], e[1]) for e in st.opening_objs.values()],
                         [(obj, first), (forged, at)])
        w.run(300)
        self.assertIsNotNone(r.vs.opening)
        self.assertEqual((r.opening_obj, r.opening_arrival), (obj, first))
        self.assertEqual(r.vs.open_arrival, first)

    def test_R185_a_forged_opening_first_does_not_block_the_genuine(self):
        """A forged object offered before the genuine one is kept (nothing
        passed under the stale certificate), but the re-verification under
        the fetched certificate takes the first offered object that passes
        under it: the genuine one, at its own first arrival."""
        w, st, r, obj, first = self.stale_cert_open()
        forged = bytearray(obj)
        forged[-1] ^= 1
        r.opening_obj, r.opening_firsts = None, {}  # forged arrives first
        st.opening_objs.clear()
        t1 = w.now + US
        w.server._on_opening(st, bytes(forged), w.now)
        w.server._on_opening(st, obj, t1)
        self.assertEqual(r.opening_obj, bytes(forged))
        w.run(300)
        self.assertIsNotNone(r.vs.opening)
        self.assertEqual((r.opening_obj, r.opening_arrival), (obj, t1))
        self.assertEqual(st.opening_objs, {})       # evicted after the fetch

    def test_R185_a_later_offer_that_verifies_keeps_the_first_arrival(self):
        """The kept object offered again once it can verify (here: the
        open's verifier session rebuilt under the right certificate) opens
        the session at its FIRST arrival, never the later one."""
        w, st, r, obj, first = self.stale_cert_open()
        right = pv.Certificate.decode(w.riders["E1"].identity.cert_bytes)
        old = r.vs
        vs = srv.ver.VerifierSession(
            cert=right, serving=st.cfg.channel.channel_id(),
            verifier_d=old.verifier_d, context_hash=old.context_hash,
            requested_t=old.requested_t, policy=w.server.p.verifier,
            budget=st.budget)
        old.state = "ended"
        st.dv.add(vs)
        vs.open_sent(old.open_send)
        r.vs = vs
        w.server._on_opening(st, obj, w.now)
        self.assertIsNotNone(r.vs.opening)
        self.assertEqual(r.opening_arrival, first)
        self.assertEqual(r.vs.open_arrival, first)

    def test_R185_forged_objects_cannot_lock_out_the_genuine_one(self):
        """Five distinct forged objects offered first still leave room for
        the genuine one, which then verifies at its own first arrival."""
        w, st, r, obj, first = self.stale_cert_open()
        r.opening_obj, r.opening_firsts = None, {}
        st.opening_objs.clear()
        for n in range(5):
            forged = bytearray(obj)
            forged[-1 - n] ^= 1
            w.server._on_opening(st, bytes(forged), w.now)
        t1 = w.now + US
        w.server._on_opening(st, obj, t1)
        w.run(300)
        self.assertIsNotNone(r.vs.opening)
        self.assertEqual((r.opening_obj, r.opening_arrival), (obj, t1))
        self.assertEqual(st.opening_objs, {})

    def test_R185_a_store_full_of_finished_opens_takes_the_genuine(self):
        """Sixteen objects kept for opens no longer in flight make room
        for an object offered to an open in flight, which then verifies
        its open from the store (here filed under another open)."""
        w, st, r, obj, first = self.stale_cert_open()
        st.opening_objs.clear()
        for n in range(srv.OPENING_OBJS_MAX):
            st.opening_objs[bytes([n]) * 32] = [b"junk%d" % n, w.now,
                                               {1000 + n}]
        r.opening_obj, r.opening_firsts = None, {}
        t1 = w.now + US
        w.server._on_opening(st, obj, t1)
        r.opening_obj = None              # as if filed under another open
        w.run(300)
        self.assertIsNotNone(r.vs.opening)
        self.assertEqual((r.opening_obj, r.opening_arrival), (obj, t1))

    def test_R185_an_open_that_verifies_gives_up_its_objects(self):
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device())], gun=None,
                 pki=pki, run=150, feeds=False)
        st = w.entrant("E1")
        self.assertIsNotNone(st.sessions[0].vs.opening)     # precondition
        self.assertEqual(st.opening_objs, {})
        self.assertEqual(st.sessions[0].opening_firsts, {})

    def test_R185_a_reverify_with_nothing_passing_keeps_the_open(self):
        w, st, r, obj, first = self.stale_cert_open()
        vs = r.vs
        w.server._reverify_opening(st, r, w.now)      # still the stale cert
        self.assertIs(r.vs, vs)
        self.assertEqual(vs.state, "opening")

    def test_R185_an_unstored_object_replayed_after_the_fetch(self):
        """The genuine object could not be stored (the store full of
        objects of the open in flight) and the open kept a forged one, so
        the re-verification after the fetch finds nothing and the open
        waits. A replay of the genuine object then verifies it, at the
        object's first arrival for that open, never the replay's."""
        w, st, r, obj, first = self.stale_cert_open()
        forged = bytearray(obj)
        forged[-1] ^= 1
        r.opening_obj, r.opening_firsts = bytes(forged), {}
        r.opening_arrival, r.opening_ok = w.now, False
        st.opening_objs.clear()
        for n in range(srv.OPENING_OBJS_MAX):
            st.opening_objs[bytes([n]) * 32] = [b"junk%d" % n, w.now,
                                               {r.index}]
        t1 = w.now + US
        w.server._on_opening(st, obj, t1)
        self.assertNotIn(srv._digest(obj), st.opening_objs)  # not stored
        r.opening_obj = bytes(forged)          # the open kept the forged
        while st.cert_wanted:                  # the fetch completes
            self.assertLess(w.T, sim.counts(900))
            w.run(1)
        self.assertEqual(r.vs.state, "opening")           # still waiting
        w.server._on_opening(st, obj, w.now)              # the replay
        self.assertIsNotNone(r.vs.opening)
        self.assertEqual((r.opening_obj, r.opening_arrival), (obj, t1))

    def test_R185_an_object_filed_under_another_open_still_verifies(self):
        """An object that failed every open's cheap check is filed under
        the newest open; the re-verification of the open it answers finds
        it in the entrant's store."""
        w, st, r, obj, first = self.stale_cert_open()
        r.opening_obj = None              # as if filed under another open
        w.run(300)
        self.assertIsNotNone(r.vs.opening)
        self.assertEqual((r.opening_obj, r.opening_arrival), (obj, first))

    def test_R185_certificate_checks_are_cached(self):
        """_cert_proven looks at every kept object for every open: each
        (object, certificate, open) is checked once."""
        from unittest import mock
        w, st, r, obj, first = self.stale_cert_open()
        for n in range(3):
            forged = bytearray(obj)
            forged[-1 - n] ^= 1
            w.server._on_opening(st, bytes(forged), w.now)
        real = srv.trust.check_statement
        calls = []

        def counted(*a, **k):
            calls.append(1)
            return real(*a, **k)
        st.stmt_checks.clear()
        with mock.patch.object(srv.trust, "check_statement", counted):
            w.server._cert_proven(st, st.cert)
            n1 = len(calls)
            w.server._cert_proven(st, st.cert)
        self.assertGreater(n1, 0)
        self.assertEqual(len(calls), n1)

    def test_R185_a_receipt_preview_at_a_future_time_freezes_nothing(self):
        w = reboot_ride("reboot", 700, at=500)
        st = w.entrant("E1")
        rc = w.server.receipt("E1", w.now + 3600 * US)
        self.assertFalse(rc["preliminary"])                 # precondition
        self.assertIsNone(st.final_at)
        w.receipt("E1")
        self.assertEqual(st.final_at, w.now)

    def test_R185_a_withdrawal_comes_before_any_expiry_in_the_poll(self):
        """The earlier session still live under a cap that this same poll
        withdraws (the later boot's clock just went out of policy): it is
        not ended."""
        w = reboot_ride("reboot", 700, at=500)
        st, old, new = rebooted(w)
        self.assertLess(st.sessions.index(old), st.sessions.index(new))
        # Revive the earlier session, live, its cap already in the past.
        old.ended, old.latched, old.vs.state = None, None, "active"
        old.last_confirm = w.now
        old.confirmed_seen = old.vs.confirmed
        self.assertLess(old.reboot_end, w.now)              # precondition
        new.vs.verdicts.append((w.now, srv.ver.VERDICT_CLOCK, "test"))
        w.server._poll_entrant(st, w.now)
        self.assertIsNone(old.reboot_end)
        self.assertIsNone(old.ended)

    def test_R185_a_withdrawn_cap_relabels_the_reboot_end(self):
        w = reboot_ride("reboot", 700, at=500)
        st, old, new = rebooted(w)
        old.ended = "lost: the device rebooted"
        new.vs.verdicts.append((w.now, srv.ver.VERDICT_CLOCK, "test"))
        w.server._poll_entrant(st, w.now)
        self.assertEqual(old.ended, "lost: reboot cap withdrawn")


class TestR185RebootTickZero(Base):
    """R185: the earlier boot ends at the later boot's tick zero, bounded
    from above by the later opening's arrival less its signed tick's span
    plus the drift bound (boot_hi), never by the later session's creation.
    With one session per entrant the server reopens only at the old
    session's idle end, up to about 315 s after the last echo, so before
    R185 a power-cycle in the last ~5 min before the gun carried the
    closeless old session into race time ("calibration unknown: no signed
    close"). Every case asserts the precondition new.created > gun, the
    case the creation cap got wrong."""

    def pre_gun(self, gun, at):
        w = reboot_ride("reboot", gun, at=at)
        st, old, new = rebooted(w)
        self.assertGreater(new.created, at_us(gun))        # precondition
        self.assertLessEqual(at_us(at), old.reboot_end)
        self.assertEqual(old.reboot_end, new.boot_hi)
        self.assertLess(old.reboot_end, at_us(gun))
        rc = w.receipt("E1")
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])
        self.assertNotIn("calibration unknown: no signed close",
                         rc["eligibility"]["settings"])
        return w, old, new

    def test_R185_power_cycled_60_s_before_the_gun(self):
        self.pre_gun(700, 640)

    def test_R185_power_cycled_200_s_before_the_gun(self):
        self.pre_gun(700, 500)

    def test_R185_power_cycled_299_s_before_the_gun_after_a_keepalive(self):
        """Just after an echo, so the idle end (and the reopen) is as late
        as it gets: about 315 s after the reboot, past the gun."""
        w, old, new = self.pre_gun(723, 424)
        self.assertLessEqual(old.last_confirm, at_us(424))
        self.assertLess(at_us(424) - old.last_confirm, 2 * US)

    def test_R185_boot_hi_is_the_opening_bracket_at_tick_zero(self):
        w = reboot_ride("reboot", 700, at=500)
        st, old, new = rebooted(w)
        vs = new.vs
        self.assertEqual(vs.open_arrival, new.opening_arrival)
        d = vs.opening.manifest.tick * vs.us_per_tick
        self.assertEqual(new.boot_hi,
                         vs.open_arrival - d + vs.mapping.widen(d))

    def test_R185_power_cycled_after_the_gun_stays_ineligible(self):
        """The old boot's session really did cover race time up to the
        reboot with no signed close: R185 does not excuse that."""
        w = reboot_ride("reboot", 700, at=750)
        st, old, new = rebooted(w)
        self.assertGreater(new.created, at_us(700))        # precondition
        self.assertEqual(old.reboot_end, new.boot_hi)
        self.assertLessEqual(at_us(750), old.reboot_end)
        rc = w.receipt("E1")
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertIn("calibration unknown: no signed close",
                      rc["eligibility"]["settings"])

    def test_R185_a_relay_delaying_the_opening_only_moves_the_cap_later(self):
        """The bound is taken on the server's own clock at the opening's
        arrival: a relay holding every line 40 s moves it later, never
        before the true reboot."""
        w = reboot_ride("reboot", 700, at=500, up={"delay_s": 40})
        st, old, new = rebooted(w)
        self.assertGreater(new.created, at_us(700))        # precondition
        self.assertLessEqual(at_us(500), old.reboot_end)
        self.assertLessEqual(old.reboot_end, new.vs.open_arrival)
        self.assertEqual(old.reboot_end, new.boot_hi)
        self.assertLess(old.reboot_end, at_us(700))
        rc = w.receipt("E1")
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])

    def test_R185_drift_at_the_policy_bound(self):
        """+-500 ppm (the policy's drift bound): never before the reboot.
        The slack above it is the opening's signing-to-arrival time (the
        open request and the object transfer) plus under one tick: 25.5 s
        at +500 ppm and 27.5 s at -500 ppm, measured 2026-12-02."""
        slack = 30 * US
        for ppm in (500, -500):
            with self.subTest(ppm=ppm):
                w = reboot_ride("reboot", 700, at=500, ppm=ppm)
                st, old, new = rebooted(w)
                self.assertGreater(new.created, at_us(700))  # precondition
                self.assertLessEqual(at_us(500), old.reboot_end)
                self.assertLessEqual(old.reboot_end, at_us(500) + slack)
                self.assertTrue(w.receipt("E1")["eligibility"]["eligible"])


class TestFixRound8BoundsLatched(Base):
    """R157 (round-7c security F5, conformance L1): the device-hold bound
    is evaluated on every poll whether or not the relay is connected, and
    once passed it is latched: a relay away across the bound that comes
    back with the recorded close echo, then the close, no longer turns a
    final, not eligible receipt eligible; a relay that never returns no
    longer keeps the receipt preliminary for good."""

    def held_ride(self, disc, back, samples):
        pki = sim.make_pki()
        held = {"echo": [], "final": [], "close": []}

        def tamper(line, t):
            p = rx_page(line)
            if p is None or t < 700:
                return [line]
            if p[0] == pv.PAGE_SESSION and is_echo(p):
                held["echo"].append(line)
                return []
            if p[0] == pv.PAGE_SESSION and is_final(p):
                held["final"].append(line)
                return []
            r = response(p)
            if r is not None and r.kind == pv.KIND_CLOSE:
                held["close"].append(line)
                return []
            return [line]
        w = sim.World([sim.RiderSpec("E1", identity=pki.device(),
                                     up={"tamper": tamper})], seed=1,
                      trust_ctx=pki.context())
        w.gun_at(200)
        w.finish_at("E1", 700)
        r = w.riders["E1"]

        def push(kind):
            st = w.entrant("E1")
            seq = st.rx_last_seq + 1
            for line in dict.fromkeys(held[kind]):
                obj = json.loads(line)
                obj["seq"] = seq
                seq += 1
                w.server.handle_line(r.conn, json.dumps(obj), w.now)

        def reconnect():
            # The hello and the recorded echo in one write: both handled
            # before the server's next poll.
            r.conn_n += 1
            r.conn = "E1#%d" % r.conn_n
            r.connected = True
            r.up.clear()
            r.down.clear()
            w.server.handle_line(r.conn, pv.format_record(pv.Hello(
                "provenance", r.token, r.relay.name)), w.now)
            push("echo")
        w.at_time(disc, r.disconnect)
        w.at_time(back, reconnect)
        w.at_time(back + 3, lambda: push("final"))
        w.at_time(back + 3, lambda: push("close"))
        out, last = [], 0
        for t in samples:
            w.run(t - last)
            last = t
            if t == samples[0]:
                w.finish_feeds()
            rc = w.receipt("E1")
            out.append((t, rc["preliminary"], rc["eligibility"]["eligible"],
                        rc["origin"]["scored_power_verified"]))
        return w, out

    def test_R157_a_held_echo_after_the_bound_changes_nothing(self):
        w, out = self.held_ride(730, 1600, [900, 1300, 1590, 1700])
        final = [o for o in out if not o[1]]
        self.assertEqual(len(final), 3, out)
        self.assertEqual({(o[2], o[3]) for o in final}, {(False, False)},
                         out)
        r = w.entrant("E1").sessions[0]
        self.assertIsNotNone(r.latched)
        self.assertIsNotNone(r.late_close_at)

    def test_R157_after_the_echo_wraps_it_changes_nothing(self):
        _w, out = self.held_ride(730, 2600, [900, 1500, 2590, 2700])
        self.assertEqual({(o[2], o[3]) for o in out if not o[1]},
                         {(False, False)}, out)

    def test_R157_a_relay_that_never_returns(self):
        pki = sim.make_pki()
        w = sim.World([sim.RiderSpec("E1", identity=pki.device())], seed=1,
                      trust_ctx=pki.context())
        w.gun_at(200)
        w.finish_at("E1", 700)
        w.at_time(680, w.riders["E1"].disconnect)
        w.run(900)
        w.finish_feeds()
        w.run(5100)
        st = w.entrant("E1")
        rc = w.receipt("E1")
        self.assertFalse(rc["preliminary"])
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertIsNotNone(st.sessions[0].ended)
        self.assertIsNotNone(st.sessions[0].latched)

    def test_R157_the_latched_bound_ignores_a_later_echo(self):
        """Conformance L1: the bound is tested on the old anchor before
        a newly confirmed counter re-anchors it."""
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                up={"tamper": close_frames()})],
                 gun=200, finish=700, pki=pki, run=2200)
        st = w.entrant("E1")
        r = st.sessions[0]
        bounds = srv.device_hold_bounds(r, w.server.p, st.rt_us)
        self.assertEqual(r.latched, bounds)
        r.vs.confirmed += 1
        w.server._session_progress(st, r, w.now + US)
        self.assertEqual(srv.device_hold_bounds(r, w.server.p, st.rt_us),
                         bounds)

    def test_R157_an_echo_past_the_bound_is_tested_before_it_anchors(self):
        """Mutant: re-anchor first. A session inside its bound until the
        poll that sees a newly confirmed counter past it latches on the
        old anchor."""
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                up={"tamper": close_frames()})],
                 gun=200, finish=700, pki=pki, run=760)
        st = w.entrant("E1")
        r = st.sessions[0]
        self.assertIsNone(r.latched)
        bound = srv.bound_of(srv.device_hold_bounds(r, w.server.p,
                                                    st.rt_us))
        r.vs.confirmed += 1
        w.server._session_progress(st, r, bound + US)
        self.assertIsNotNone(r.latched)
        self.assertEqual(srv.bound_of(srv.device_hold_bounds(
            r, w.server.p, st.rt_us)), bound)

    def test_R157_an_unpolled_confirm_does_not_move_the_bound(self):
        """Mutant N23: until a poll re-anchors it, the bound counts from
        the confirmed counter its anchor belongs to, not a newer one."""
        import types
        p = srv.RacePolicy()
        vs = types.SimpleNamespace(next_counter=11, confirmed=4,
                                   close_counter=10)
        r = types.SimpleNamespace(vs=vs, last_confirm=1000 * US,
                                  opened_at=10, created=0, confirmed_seen=4)
        bounds = srv.device_hold_bounds(r, p, 0)
        vs.confirmed = 8                     # echoed, not yet polled
        self.assertEqual(srv.device_hold_bounds(r, p, 0), bounds)
        r.confirmed_seen = 8                 # the poll re-anchors
        self.assertLess(srv.device_hold_bounds(r, p, 0)[1], bounds[1])


class TestFixRound8MutantGaps(Base):
    """Round-8 mutants that survived the first pass (N20, N21, N22,
    N26)."""

    def test_R154_a_live_session_covers_to_now(self):
        """N20: a live session covers race time up to now, however long
        since its last verified point."""
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device())], gun=200,
                 pki=pki, run=1000, feeds=False)
        st = w.entrant("E1")
        self.assertIsNone(st.sessions[0].ended)
        cov = srv._Judge(w.server, st, w.now + 400 * US).session_cover()
        self.assertFalse(cov["insufficient"], cov)

    def test_R155_a_reboot_shortens_a_latched_bound(self):
        """N21: the reboot end also caps bounds already latched."""
        import types
        r = types.SimpleNamespace(latched=(900 * US, 1200 * US),
                                  reboot_end=500 * US)
        self.assertEqual(srv.device_hold_bounds(r, srv.RacePolicy(), 0),
                         (500 * US, 500 * US))

    def test_R155_a_session_of_an_earlier_boot_is_ended(self):
        """N22: an active session past its (reboot-capped) life bound is
        ended at the next poll."""
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device())], gun=None,
                 pki=pki, run=150, feeds=False)
        st = w.entrant("E1")
        r = st.sessions[0]
        self.assertEqual(r.vs.state, "active")
        r.reboot_end = w.now - US
        w.server._expire(st, r, w.now)
        self.assertEqual(r.ended, "lost: the device rebooted")
        self.assertIsNotNone(r.latched)

    def test_R185_the_reboot_reason_only_when_the_cap_ended_it(self):
        """A cap later than the uncapped life bound did not end the
        session: the reason stays "past the device-hold bound"."""
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device())], gun=None,
                 pki=pki, run=150, feeds=False)
        st = w.entrant("E1")
        r = st.sessions[0]
        r.latched = (w.now - 2 * US, None)
        r.reboot_end = w.now - US
        w.server._expire(st, r, w.now)
        self.assertEqual(r.ended, "lost: past the device-hold bound")
        # The bound that ends it is the close bound once one exists.
        w = race([sim.RiderSpec("E1", identity=pki.device())], gun=None,
                 pki=pki, run=150, feeds=False)
        st = w.entrant("E1")
        r = st.sessions[0]
        r.latched = (w.now + 1000 * US, w.now - 2 * US)
        r.reboot_end = w.now - US
        w.server._expire(st, r, w.now)
        self.assertEqual(r.ended, "lost: past the device-hold bound")

    def test_R156_a_close_that_does_not_join_is_refetched(self):
        """N26: frames that do not join into an object are discarded and
        refetched inside the bound."""
        from unittest import mock
        pki = sim.make_pki()
        rec = close_recorder()
        w = race([sim.RiderSpec("E1", identity=pki.device(),
                                up={"tamper": rec})],
                 gun=200, finish=700, pki=pki, run=760)
        st = w.entrant("E1")
        key = (pv.KIND_CLOSE, next(iter(rec.store))[1])
        st.partials.pop(key, None)

        def bad(_frames):
            raise pv.MalformedError("test")
        with mock.patch.object(pv, "join_object", bad):
            for (k, t, i), d in sorted(rec.store.items()):
                w.server._response(st, pv.ResponseFrame(k, t, i, d).encode(),
                                   w.now)
        self.assertEqual(st.stats.get("close_refetched", 0), 1)
        self.assertEqual(st.partials[key].parts, {})


# ── review finding 4: the final verdict latches (R157) ────────────────────


def second_list(pki, entries, sequence=2):
    """A revocation list of `pki`'s maker, signed by its root."""
    return pv.RevocationList(
        pki.mfr, sequence, sim.UNIX_AT_ZERO,
        pv.key_id(pv.compressed_of(pki.root_d)),
        tuple(pv.RevocationEntry(k, e, i) for k, e, i in entries)
    ).signed_by(pki.root_d)


class TestFinalReceiptLatch(Base):
    """Review finding 4 (owner ruling: latch fully). A feed record after
    close_feed() or after the receipt went final is dropped and counted;
    the first final receipt is served from then on, and a revocation
    learned after it is noted, not applied."""

    def final_ride(self, feeds=True):
        """A ride whose receipt is final and eligible, under a sequence-1
        revocation list (min_sequence 1, so a later list is not stale)."""
        pki = sim.make_pki(min_sequence=1)
        dev = pki.device()
        other = pv.key_fingerprint(pki.device().certificate.public_key)
        ctx = pki.context(revoke=[(pv.REVOKE_FINGERPRINT,
                                   sim.UNIX_AT_ZERO + 10 ** 6, other)])
        w = race([sim.RiderSpec("E1", identity=dev)], gun=200, finish=700,
                 trust_ctx=ctx, feeds=feeds)
        return w, pki, dev, ctx

    def late_sample(self, fs, t0_us, seq=None):
        """A sample on the feed's channel over [t0, t0 + 2 s) at 900 W."""
        ch = fs.samples[-1][4]
        return pv.Sample(fs.last_seq + 1 if seq is None else seq,
                         t0_us // srv.MS, 2000, 900, True, ch)

    def test_records_after_close_feed_are_dropped(self):
        w, _pki, _dev, _ctx = self.final_ride()
        st = w.entrant("E1")
        fs = st.feed
        self.assertTrue(fs.closed)
        rc = w.receipt("E1")
        self.assertFalse(rc["preliminary"])                 # precondition
        samples, header = fs.stats["samples"], fs.header
        name = st.cfg.feed.name
        # A delayed record over race time, and a header (accepted as a
        # repeat before the fix, so counted under another key).
        w.server.feed_record(name, self.late_sample(fs, 400 * srv.US), w.now)
        w.server.feed_record(name, dataclasses.replace(fs.header), w.now)
        self.assertEqual(fs.stats["after_close"], 2)
        self.assertEqual(fs.stats["samples"], samples)
        self.assertEqual(fs.stats.get("feed_repeated", 0), 0)
        self.assertIs(fs.header, header)
        # The judge itself, past the latch, holds nothing new: only the
        # drop counter moved.
        fresh = judged(w, "E1")
        self.assertEqual(fresh["feed_counts"]["after_close"], 2)
        fresh["feed_counts"] = rc["feed_counts"]
        self.assertEqual(fresh, rc)

    def test_close_before_final_is_counted_in_the_final_receipt(self):
        """A record dropped after close and before the first final receipt
        is in that receipt's feed counts."""
        w, _pki, _dev, _ctx = self.final_ride()
        st = w.entrant("E1")
        w.server.feed_record(st.cfg.feed.name,
                             self.late_sample(st.feed, 400 * srv.US), w.now)
        rc = w.receipt("E1")
        self.assertEqual(rc["feed_counts"]["after_close"], 1)
        self.assertEqual(st.feed.closed_at, w.now)

    def test_an_open_feed_keeps_the_receipt_preliminary(self):
        """Review finding 4 (main session ruling): while the scored feed
        is open the receipt stays preliminary and latches nothing, so a
        late in-race sample is still taken; after close_feed() the receipt
        goes final and a sample is dropped."""
        w, _pki, _dev, _ctx = self.final_ride(feeds=False)
        st = w.entrant("E1")
        fs = st.feed
        self.assertFalse(fs.closed)
        rc = w.receipt("E1")
        self.assertTrue(rc["preliminary"])
        self.assertIsNone(st.final_at)
        n = fs.stats["samples"]
        w.server.feed_record(st.cfg.feed.name,
                             self.late_sample(fs, 400 * srv.US), w.now)
        self.assertEqual(fs.stats["samples"], n + 1)
        self.assertEqual(fs.stats.get("after_final", 0), 0)
        self.assertTrue(w.receipt("E1")["preliminary"])
        w.server.close_feed(st.cfg.feed.name)
        rc = w.receipt("E1")
        self.assertFalse(rc["preliminary"])
        self.assertIsNotNone(st.final_at)
        w.server.feed_record(st.cfg.feed.name,
                             self.late_sample(fs, 420 * srv.US), w.now)
        self.assertEqual(fs.stats["after_close"], 1)
        self.assertEqual(fs.stats["samples"], n + 1)
        self.assertEqual(w.receipt("E1"), rc)

    def test_an_open_feed_still_completes_a_preliminary_receipt(self):
        pki = sim.make_pki()
        w = race([sim.RiderSpec("E1", identity=pki.device())], gun=200,
                 finish=700, run=500, pki=pki, feeds=False)
        st = w.entrant("E1")
        rc = w.receipt("E1")
        self.assertTrue(rc["preliminary"])
        self.assertIsNone(st.final_at)
        before = st.feed.stats["samples"]
        w.run(290)
        w.finish_feeds()
        self.assertGreater(st.feed.stats["samples"], before)
        rc = w.receipt("E1")
        self.assertFalse(rc["preliminary"])
        self.assertTrue(rc["eligibility"]["eligible"])
        self.assertEqual(st.feed.stats.get("after_close", 0), 0)

    def test_a_receipt_before_the_race_ends_latches_nothing(self):
        """With no gun and no end, and the feed closed, nothing is pending,
        so the receipt is not preliminary; but the race has not ended, so
        it is not final and latches nothing."""
        w = sim.World([sim.RiderSpec("E1")], seed=1)
        w.run(35)
        st = w.entrant("E1")
        w.server.close_feed(st.cfg.feed.name)
        self.assertFalse(w.receipt("E1")["preliminary"])    # precondition
        self.assertIsNone(st.final_at)
        self.assertIsNone(st.final_receipt)

    def test_a_revocation_learned_after_final_is_noted_not_applied(self):
        w, pki, dev, ctx = self.final_ride()
        st = w.entrant("E1")
        rc = w.receipt("E1")
        self.assertFalse(rc["preliminary"])                 # precondition
        self.assertTrue(rc["eligibility"]["eligible"])
        fp = pv.key_fingerprint(dev.certificate.public_key)
        out = ctx.apply_revocations([second_list(pki, [(
            pv.REVOKE_FINGERPRINT, sim.UNIX_AT_ZERO + 400, fp)]).encode()],
            now=sim.UNIX_AT_ZERO)
        self.assertTrue(out[0].accepted, out)
        # Unlatched, the same server state is now revoked.
        fresh = judged(w, "E1")
        self.assertIn(srv.V_REVOKED, fresh["eligibility"]["chain"])
        self.assertEqual(w.receipt("E1"), rc)
        self.assertEqual(w.receipt("E1"), rc)
        # Every final time agrees, the race end itself included.
        self.assertGreater(st.final_at, st.final_end)       # precondition
        self.assertEqual(w.server.receipt("E1", st.final_end), rc)
        notes = [n for n in st.notes if n[1] == "revocation learned after "
                 "final receipt; not applied (R157)"]
        self.assertEqual(len(notes), 1)
        # A served copy is the caller's: changing it changes nothing.
        w.receipt("E1")["eligibility"]["eligible"] = False
        self.assertEqual(w.receipt("E1"), rc)

    def test_a_finish_after_final_is_noted_not_applied(self):
        w, _pki, _dev, _ctx = self.final_ride()
        st = w.entrant("E1")
        rc = w.receipt("E1")
        finished = st.finished
        w.server.finish("E1", finished - 100 * srv.US, w.now)
        self.assertEqual(st.finished, finished)
        self.assertTrue(any(n[1] == "finish not applied: the receipt is "
                            "final (R157)" for n in st.notes))
        self.assertEqual(w.receipt("E1"), rc)

    def test_a_receipt_before_the_race_end_is_still_computed(self):
        from unittest import mock
        w, _pki, _dev, _ctx = self.final_ride()
        st = w.entrant("E1")
        w.receipt("E1")
        real = srv._Judge.receipt
        with mock.patch.object(srv._Judge, "receipt", autospec=True,
                               side_effect=real) as calls:
            w.receipt("E1")
            w.server.receipt("E1", w.now + 3600 * srv.US)
            w.server.receipt("E1", st.final_end)
            self.assertEqual(calls.call_count, 0)
            w.server.receipt("E1", st.final_end - 1)
            self.assertEqual(calls.call_count, 1)

if __name__ == "__main__":
    unittest.main()
