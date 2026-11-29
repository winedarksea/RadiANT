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
import json
import os
import pathlib
import random
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_race_relay as relay  # noqa: E402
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


def inflate(factor, start_s, end_s):
    """A legacy-hop tamper scaling the instantaneous power the scorer sees
    on page 0x10 inside [start_s, end_s) (relay time)."""
    def tamper(line, t_s):
        obj = json.loads(line)
        if obj.get("rec") == "page" and start_s <= t_s < end_s:
            p = bytearray.fromhex(obj["p"])
            if p[0] == 0x10:
                w = int((p[6] | p[7] << 8) * factor)
                p[6], p[7] = w & 0xFF, w >> 8
                obj["p"] = bytes(p).hex()
                return [json.dumps(obj)]
        return [line]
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
    """A world with a gun and a finish, run to the end. With `pki` the race
    is in competition mode with run-time keys."""
    if pki is not None:
        kw.setdefault("trust_ctx", pki.context())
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
        self.assertEqual(st.stats["status_2"], 1)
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
        """Power alternating every 8 s; the scored stream 4 s late, far
        outside the mapping interval: no offset clears every window."""
        def power(t):
            return 400 if int(t // 8) % 2 else 100
        ok = race([sim.RiderSpec("E1", power=power)], gun=200, finish=900)
        self.assertNotIn(srv.V_MISMATCH, verdicts(ok.receipt("E1")))
        late = race([sim.RiderSpec("E1", power=power,
                                   legacy={"delay_s": 4.0})],
                    gun=200, finish=900)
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
        b = [i["boundary"] for i in rc["intervals"] if "boundary" in i]
        self.assertEqual(sorted(x["line"] for x in b), ["finish", "start"])
        for x in b:
            self.assertLessEqual(x["gap_j"], x["energy_j"])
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


if __name__ == "__main__":
    unittest.main()
