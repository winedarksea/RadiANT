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
from types import SimpleNamespace

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_race_relay as relay  # noqa: E402
import ant_race_server as srv  # noqa: E402
import ant_race_sim as sim  # noqa: E402
import test_ant_race_acceptance as A  # noqa: E402

US = srv.US
# Legacy pages: the relay passes these up-link whatever it withholds.
LEGACY = (0x10, 0x19, 0x11, 0x12, 0x50, 0x51)


def S(t_s: float) -> int:
    """Server time of world second t_s."""
    return sim.server_us(sim.counts(t_s))


def set_feed(samples, a_us, b_us, *, watts=None, add_w=0.0):
    """Scored samples with [a_us, b_us) set to `watts` (or raised by
    `add_w`) and marked fresh."""
    out = []
    for t0, t1, w_, fr, ch in samples:
        if t1 <= a_us or t0 >= b_us:
            out.append((t0, t1, w_, fr, ch))
            continue
        if t0 < a_us:
            out.append((t0, a_us, w_, fr, ch))
        nw = watts if watts is not None else max(0, w_ + add_w)
        out.append((max(t0, a_us), min(t1, b_us), nw, True, ch))
        if t1 > b_us:
            out.append((b_us, t1, w_, fr, ch))
    return out


def edited_receipt(w, fn, eid="A"):
    """The receipt with the scored feed edited by fn (restored after),
    judged directly: the served receipt latches once final (R157)."""
    fs = w.entrant(eid).feed
    keep = fs.samples
    fs.samples = fn(list(keep))
    try:
        return srv._Judge(w.server, w.entrant(eid), w.now).receipt()
    finally:
        fs.samples = keep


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


# ── M1 / R177: one bad certificate is sticky ───────────────────────────────


def _forged_cert() -> bytes:
    """A well-formed certificate signed by an attacker's own key (no batch
    the server holds verifies it)."""
    d = pv.p256.generate_private_key()
    return pv.Certificate(
        assurance=0, issuer_key_id=bytes(8), manufacturer_id=0x0123,
        model=1, hw_revision=1, profiles=0b011, serial=1, issue_date=1,
        equipment_type=pv.CLASS_TRAINER,
        public_key=pv.compressed_of(d)).signed_by(d).encode()


def _replay_then_cert(w, eid, cert_bytes, replay_at=112.0, cert_at=116.0):
    """r02b: a replay of the rider's own opening statement (its signature
    fails under the new open's key, so the server fetches the certificate
    again), then a certificate object on both toggles."""
    rider = w.riders[eid]

    def replay_opening():
        obj = w.entrant(eid).sessions[0].opening_obj
        for tog in (0, 1):
            rider.injected_pages += [(0, f) for f in pv.split_object(
                pv.KIND_STATEMENT, tog, pv.STATEMENT_OPEN, obj)]

    def inject_cert():
        for tog in (0, 1):
            rider.injected_pages += [(0, f) for f in pv.split_object(
                pv.KIND_CERT, tog, 0, cert_bytes)]
    w.at_time(replay_at, replay_opening)
    w.at_time(cert_at, inject_cert)


class M1CertificateRefusal(unittest.TestCase):
    """Audit M1 (reproducers r02, r02b): an unauthenticated certificate
    object injected while the server fetched the certificate set
    EntrantState.refused for good; mid-race (after a replayed opening made
    the server fetch again) the whole ride became "refused" although its
    first session stayed verified."""

    def _pen(self, inject):
        w = sim.World([sim.RiderSpec("A")], seed=7)
        r = w.riders["A"]
        if inject == "object":
            r.injected_pages = [(sim.counts(1.5), f) for f in
                                pv.split_object(pv.KIND_CERT, 1, 0,
                                                _forged_cert())]
        else:
            # One corrupted copy of the genuine certificate's last frame,
            # arriving before the genuine frame 20 does.
            genuine = pv.split_object(pv.KIND_CERT, 0, 0x00,
                                      r.identity.cert_bytes)
            bad = bytearray(genuine[20])
            bad[3] ^= 0x01
            r.injected_pages = [(sim.counts(1.5), bytes(bad))]
        w.run(120)
        return w

    def test_R177_forged_certificate_in_the_pen_is_a_failed_fetch(self):
        for inject in ("object", "one-frame"):
            with self.subTest(inject=inject):
                w = self._pen(inject)
                st = w.entrant("A")
                self.assertIsNone(st.refused)
                self.assertGreaterEqual(st.stats["cert_failed"], 1)
                self.assertIsNotNone(st.cert)
                self.assertTrue(any(v.state == "active"
                                    for v in w.sessions("A")))
                rc = w.receipt("A")
                self.assertFalse([x for x in rc["eligibility"]["settings"]
                                  if x.startswith("refused")])

    def _mid_race(self, cert_of):
        # Fresh revocation data: a list revoking another device's key.
        pki = sim.make_pki(min_sequence=1)
        other = pki.device(serial=0x4444)
        rev = [(pv.REVOKE_FINGERPRINT, sim.UNIX_AT_ZERO,
                pv.key_fingerprint(other.certificate.public_key))]
        w = sim.World([sim.RiderSpec("V", identity=pki.device())], seed=21,
                      trust_ctx=pki.context(revoke=rev))
        w.gun_at(90)
        w.finish_at("V", 330)
        w.at_time(100.0, lambda: w.server.request_sessions("V", 2))
        _replay_then_cert(w, "V", cert_of(other))
        w.run(460)
        w.finish_feeds()
        return w

    def test_R177_forged_certificate_mid_race_costs_nothing(self):
        w = self._mid_race(lambda other: _forged_cert())
        st = w.entrant("V")
        rc = w.receipt("V")
        self.assertIsNone(st.refused)
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])
        self.assertTrue(rc["origin"]["scored_power_verified"])

    def test_R181_replayed_refused_certificate_mid_race_is_not_final(self):
        """Another device's genuine revoked certificate, replayed mid-race
        (R177's residual): no opening statement of ours verifies under its
        key, so it is not final (R181); the kept certificate goes on and
        the ride is unaffected."""
        w = self._mid_race(lambda other: other.cert_bytes)
        st = w.entrant("V")
        rc = w.receipt("V")
        self.assertIsNone(st.refused)
        self.assertIn("revoked", st.cert_refused_unproven or "")
        self.assertEqual(rc["eligibility"]["settings"], [])
        self.assertEqual(len(st.sessions[0].vs.checkpoints), 40)
        self.assertTrue(rc["eligibility"]["eligible"], rc["eligibility"])
        self.assertTrue(rc["origin"]["scored_power_verified"])

    def test_R181_proven_refusal_is_final_and_keeps_verified_sessions(self):
        """The device's OWN certificate refused on a refetch: its key
        verified our opening statement, so the refusal is final. It stops
        new sessions; the verified session is not marked (R177)."""
        pki = sim.make_pki()
        w = sim.World([sim.RiderSpec("V", identity=pki.device())], seed=21,
                      trust_ctx=pki.context())
        w.run(60)
        s, st = w.server, w.entrant("V")
        self.assertIsNotNone(st.sessions[0].vs.opening)
        rejected = s.trust.check_chain(_forged_cert(), s.race.unix_s(w.now))
        self.assertFalse(rejected.accepted)
        s.trust.check_chain = lambda *a, **k: rejected
        st.cert_wanted = True
        st.cert_checks = 0
        s._on_cert(st, w.riders["V"].identity.cert_bytes, w.now)
        self.assertIn("certificate rejected", st.cert_refused or "")
        self.assertTrue(st.refused_after_verified)
        self.assertIsNone(st.cert_refused_unproven)
        rc = s.receipt("V", w.now)
        self.assertFalse([x for x in rc["eligibility"]["settings"]
                          if x.startswith("refused")])
        self.assertEqual(rc["provenance"]["certificate_refused"],
                         st.cert_refused)

    def _bare(self):
        pki = sim.make_pki()
        ch = pv.Channel(1000, 0x0B, 5)
        s = srv.RaceServer(srv.RaceConfig("race-1"), [srv.EntrantConfig(
            "A", b"\x01" * 16, ch, srv.FeedInput("feed-A"))],
            trust_ctx=pki.context())
        now = 10 * US
        s.handle_line("connA", json.dumps({
            "rec": "hello", "v": 1, "role": "provenance",
            "token": (b"\x01" * 16).hex(), "relay": "x"}), now)
        s.poll(now)
        return s, pki, ch, now

    def test_R177_only_failed_fetches_give_certificate_unavailable(self):
        """Given up only on the fetch timeout (the object timeout), then as
        an absent certificate: "no provenance", re-probed under R98; never
        a refusal."""
        s, _pki, _ch, now = self._bare()
        st = s.entrants["A"]
        s._on_cert(st, _forged_cert(), now)
        self.assertIsNone(st.refused)
        self.assertTrue(st.cert_wanted)
        t = now
        while t < now + int(s.p.object_timeout_s * US) - US:
            t += US
            s.poll(t)
        self.assertFalse(st.no_provenance)
        for _ in range(3):
            t += US
            s.poll(t)
        self.assertTrue(st.no_provenance)
        self.assertTrue(st.no_provenance_standing)
        self.assertIsNone(st.refused)
        self.assertIn("certificate unavailable", [n[1] for n in st.notes])

    def test_R177_genuine_certificate_after_a_forged_one_is_kept(self):
        s, pki, ch, now = self._bare()
        st = s.entrants["A"]
        s._on_cert(st, _forged_cert(), now)
        ident = pki.device(serving=ch.channel_id())
        s._on_cert(st, ident.cert_bytes, now + US)
        self.assertIsNone(st.refused)
        self.assertIsNone(st.cert_failed_since)
        self.assertEqual(st.cert_bytes, ident.cert_bytes)

    def test_R181_genuine_refusal_in_the_pen_is_reprobed(self):
        """q10 b, b2, c: another device's genuine certificate refused for
        any reason (a serving type it does not permit, revoked, the
        published development key) injected in the pen is not final: no
        opening statement has verified under it. Re-probed under R98; the
        genuine certificate is kept when it comes."""
        import gen_provenance_vectors as g1
        pki = sim.make_pki(min_sequence=1)
        other = pki.device(serial=0x4444)
        rev = [(pv.REVOKE_FINGERPRINT, sim.UNIX_AT_ZERO,
                pv.key_fingerprint(other.certificate.public_key))]

        def cert_with(profiles, serial):
            d = pv.p256.generate_private_key()
            return pv.Certificate(
                assurance=0, issuer_key_id=pv.key_id(pki.batch.public_key),
                manufacturer_id=pki.mfr, model=0x0102, hw_revision=3,
                profiles=profiles, serial=serial, issue_date=g1.ISSUE_DAY,
                equipment_type=pv.CLASS_TRAINER,
                public_key=pv.compressed_of(d)).signed_by(
                    pki.batch_d).encode()
        cases = (("b", 0x11, cert_with(0b001, 8)),
                 ("b2", 0x0B, cert_with(0b010, 9)),
                 ("c", 0x0B, other.cert_bytes),
                 ("dev", 0x0B, pki.device(
                     device_d=g1.vector_key("device")).cert_bytes))
        for name, devtype, cert in cases:
            with self.subTest(case=name):
                ch = pv.Channel(1000, devtype, 5)
                s = srv.RaceServer(srv.RaceConfig("race-1"), [
                    srv.EntrantConfig("A", b"\x01" * 16, ch,
                                      srv.FeedInput("feed-A"))],
                    trust_ctx=pki.context(revoke=rev))
                now = 10 * US
                s.handle_line("connA", json.dumps({
                    "rec": "hello", "v": 1, "role": "provenance",
                    "token": (b"\x01" * 16).hex(), "relay": "x"}), now)
                s.poll(now)
                st = s.entrants["A"]
                chain = s.trust.check_chain(cert, s.race.unix_s(now),
                                            serving=ch.channel_id())
                self.assertFalse(chain.accepted)
                s._on_cert(st, cert, now)
                self.assertIsNone(st.refused)
                self.assertIsNotNone(st.cert_refused_unproven)
                self.assertTrue(st.no_provenance)
                self.assertTrue(st.cert_wanted)
                rc = s.receipt("A", now)
                self.assertFalse([x for x in rc["eligibility"]["settings"]
                                  if x.startswith("refused")])
                # R98: probed again after reprobe_s.
                t = now + int(s.p.reprobe_s * US) + US
                s.poll(t)
                self.assertFalse(st.no_provenance)
                own = pki.device(serving=ch.channel_id())
                if devtype == 0x0B:
                    s._on_cert(st, own.cert_bytes, t + US)
                    self.assertEqual(st.cert_bytes, own.cert_bytes)
                    self.assertIsNone(st.cert_refused_unproven)


class R182RefusalStateAndCertCap(unittest.TestCase):
    """Re-check LOWs F3 and F5 (R182)."""

    def _bare(self):
        pki = sim.make_pki()
        ch = pv.Channel(1000, 0x0B, 5)
        s = srv.RaceServer(srv.RaceConfig("race-1"), [srv.EntrantConfig(
            "A", b"\x01" * 16, ch, srv.FeedInput("feed-A"))],
            trust_ctx=pki.context())
        now = 10 * US
        s.handle_line("connA", json.dumps({
            "rec": "hello", "v": 1, "role": "provenance",
            "token": (b"\x01" * 16).hex(), "relay": "x"}), now)
        s.poll(now)
        return s, pki, ch, now

    def test_R182_vouch_and_certificate_refusals_both_show(self):
        """F3: a standing-vouch refusal is never masked by a later
        certificate refusal (they were one field)."""
        s, _pki, _ch, now = self._bare()
        st = s.entrants["A"]
        st.vouch_refused = "standing vouch bit [0]"
        st.cert_refused = "certificate rejected: revoked-device-key"
        rc = s.receipt("A", now)
        self.assertIn("refused: standing vouch bit [0]",
                      rc["eligibility"]["settings"])
        self.assertIn("refused: certificate rejected: revoked-device-key",
                      rc["eligibility"]["settings"])
        # A certificate refusal after verified sessions drops only its own
        # line (R177); the vouch refusal stays.
        st.refused_after_verified = True
        rc = s.receipt("A", now)
        self.assertEqual([x for x in rc["eligibility"]["settings"]
                          if x.startswith("refused")],
                         ["refused: standing vouch bit [0]"])
        self.assertEqual(rc["provenance"]["vouch_refused"],
                         st.vouch_refused)
        self.assertEqual(st.refused, st.cert_refused)

    def test_R182_certificate_checks_are_capped_per_fetch_window(self):
        """F5: at most cert_checks_per_fetch (8) chain checks per fetch
        window; later objects are dropped unchecked; the R98 re-probe
        opens a new window."""
        s, pki, ch, now = self._bare()
        st = s.entrants["A"]
        self.assertEqual(s.p.cert_checks_per_fetch, 8)
        calls = []
        real = s.trust.check_chain

        def counting(*a, **k):
            calls.append(1)
            return real(*a, **k)
        s.trust.check_chain = counting
        for i in range(12):
            s._on_cert(st, _forged_cert(), now + i)
        self.assertEqual(len(calls), 8)
        self.assertEqual(st.stats["cert_unchecked"], 4)
        own = pki.device(serving=ch.channel_id())
        s._on_cert(st, own.cert_bytes, now + 20)
        self.assertIsNone(st.cert)          # dropped unchecked
        # The fetch window ends (timeout, then R98), and a new one opens.
        t = now + int((s.p.object_timeout_s + s.p.reprobe_s) * US) + 5 * US
        s.poll(now + int(s.p.object_timeout_s * US) + 2 * US)
        s.poll(t)
        self.assertEqual(st.cert_checks, 0)
        s._on_cert(st, own.cert_bytes, t + US)
        self.assertEqual(st.cert_bytes, own.cert_bytes)
        self.assertEqual(len(calls), 9)


# ── H2 / R176: separate budgets (residue 2, pass 2 F2) ─────────────────────


class H2OneExcludedTimeBudget(unittest.TestCase):
    """Audit H2 (reproducers p01, p02): uncovered race time, excluded
    settings time and long-gap excluded time each had their own 300 s
    budget, so one eligible ride could hold a 280 s start hole and a 291 s
    interior gap (p01 d), or the hole and a 288 s unreported epoch (p02 b),
    with x1.7 to x2.6 scored energy. R176: one budget, no time counted
    twice; require_verified_start keeps its default."""

    GUN, FIN = 120.0, 1320.0

    def hole_ride(self, t0=336.0, gap=None):
        """The relay passes no provenance page before t0 (the first
        session opens after the gun: a start hole) and drops every
        checkpoint in `gap`."""
        def pred(t, p):
            if t0 is not None and t < t0 and p[0] not in LEGACY:
                return True
            return bool(gap and gap[0] <= t < gap[1] and
                        A.is_checkpoint(p))
        spec = A.rider("A", power=lambda t: 250,
                       up={"tamper": A.drop_up(pred)})
        return A.ride([spec], gun=self.GUN, finish=self.FIN, tail=400)

    def test_R176_start_hole_and_interior_gap_share_one_budget(self):
        r = self.hole_ride(gap=(700, 972)).receipt("A")
        cov = r["coverage"]
        self.assertGreater(cov["not_covered_s"], 270)
        self.assertLess(cov["not_covered_s"], 300)
        self.assertGreater(cov["long_gap_excluded_s"], 280)
        self.assertLess(cov["long_gap_excluded_s"], 300)
        self.assertGreaterEqual(r["eligibility"]["excluded_s"], 300)
        self.assertIn("long gaps: excluded time", r["eligibility"]["race"])
        self.assertFalse(r["eligibility"]["eligible"])

    def test_R176_start_hole_alone_under_the_threshold_stays_eligible(self):
        """The residual R176 leaves: a 280 s hole alone is under the one
        budget (SPV stays false: "not covered")."""
        r = self.hole_ride().receipt("A")
        self.assertAlmostEqual(r["eligibility"]["excluded_s"],
                               r["coverage"]["not_covered_s"], delta=0.01)
        self.assertTrue(r["eligibility"]["eligible"], r["eligibility"])
        self.assertFalse(r["origin"]["scored_power_verified"])

    def test_R176_start_hole_and_unreported_epoch_share_one_budget(self):
        """p02 b: a 280 s start hole, then 275 s under an unreported x2
        gain epoch (statement fetches withheld, gain restored)."""
        blip = (700.5, 975.5)
        fin = 1620.0

        def power(t):
            return 500 if blip[0] <= t < blip[1] else 250

        def up(t, p):
            return t < 336 and p[0] not in LEGACY

        def down(t, f):
            return (blip[0] - 1 <= t < blip[1] and f[0] == pv.PAGE_TRANSFER
                    and f[2] >> 4 == pv.OP_GET_STATEMENT)

        def setup(w):
            r = w.riders["A"]
            w.at_time(blip[0], lambda: r.device.change(
                r.device_at(), left_gain=20000))
            w.at_time(blip[1], lambda: r.device.change(
                r.device_at(), left_gain=10000))
        spec = A.rider("A", power=power, up={"tamper": A.drop_up(up)},
                       down={"tamper": A.drop_down(down)})
        r = A.ride([spec], gun=self.GUN, finish=fin, tail=400,
                   setup=setup).receipt("A")
        nc = r["coverage"]["not_covered_s"]
        settings_s = r["settings"]["excluded_s"]
        self.assertLess(nc, 300)
        self.assertLess(settings_s, 300)
        self.assertEqual(r["coverage"]["long_gap_excluded_s"], 0)
        # Disjoint here: the union is the sum.
        self.assertAlmostEqual(r["eligibility"]["excluded_s"],
                               nc + settings_s, delta=1.0)
        self.assertIn("excluded time: not covered and settings",
                      r["eligibility"]["race"])
        self.assertFalse(r["eligibility"]["eligible"])

    def test_R176_no_time_counted_twice(self):
        """Overlapping spans (a settings span inside uncovered time, a gap
        meeting it) are a union in race time."""
        spans = [(0, 100 * US), (50 * US, 150 * US), (140 * US, 160 * US),
                 (200 * US, 210 * US)]
        self.assertEqual(srv._Judge.excluded_seconds(spans), 170.0)

    def test_R176_uncovered_spans_sum_to_not_covered(self):
        r = self.hole_ride(gap=(700, 972)).receipt("A")
        cov = r["coverage"]
        self.assertAlmostEqual(
            sum(y - x for x, y in cov["uncovered"]) / US,
            cov["not_covered_s"], delta=1e-6)


# ── M2 / R178: one-key flag usable for griefing (no code change) ───────────


class M2OneKeyFlagPinned(unittest.TestCase):
    """Audit M2 (reproducer r03), R178: an accepted denial. A second
    entrant whose relay hears the victim's certified trainer opens its own
    genuine session in the trainer's second slot; the one-key flag names
    BOTH entrants and the victim's ride is not eligible. The server does
    not pick a winner: the platform resolves the flag (both receipts name
    each other). This pins that behaviour; a change to it is a ruling."""

    def test_R178_both_receipts_name_each_other(self):
        pki = sim.make_pki()
        ident = pki.device()
        specs = [sim.RiderSpec("V", identity=ident),
                 sim.RiderSpec("X", identity=ident, connect_s=20.0)]
        w = sim.World(specs, seed=11, trust_ctx=pki.context())
        V, X = w.riders["V"], w.riders["X"]
        heard = V.link.on_broadcast

        def both(ch, page):
            heard(ch, page)
            X.link.on_broadcast(ch, page)
        V.link.on_broadcast = both

        def x_step():
            T = X.next_T
            X.next_T += X.period
            at = V.device_at(T)
            X.link.attempt(lambda f: V.device.receive(f, at), X.loss.lost,
                           X.t_s(T))
        X.step = x_step
        w.gun_at(90)
        w.finish_at("V", 330)
        w.finish_at("X", 330)
        w.run(460)
        w.finish_feeds()
        rv, rx = w.receipt("V"), w.receipt("X")
        self.assertEqual([f["entrant"] for f in rv["flags"]["one_key"]],
                         ["X"])
        self.assertEqual([f["entrant"] for f in rx["flags"]["one_key"]],
                         ["V"])
        self.assertFalse(rv["eligibility"]["eligible"])
        self.assertFalse(rx["eligibility"]["eligible"])
        self.assertEqual(rv["eligibility"]["chain"], [])
        self.assertEqual(rv["eligibility"]["energy"], [])


# ── M3 / R179: gun residual larger than R167b's figure ─────────────────────


class M3StraddleCeiling(unittest.TestCase):
    """Audit M3 (reproducer p03): with the relay dropping checkpoints
    around the gun, a 32.0 s gun straddle kept SPV and eligibility with its
    3.8 s race side scored at 6,528 W (+23.9 kJ over 250 W): R140's
    verified total bounds the energy, not its race-side share. R179: the
    race side's scored energy is capped at boundary_ceiling_w (2,500 W) x
    its seconds; above it is a straddle mismatch (an eligibility reason).

    Residual re-measured on this tree (p03, binary search for the largest
    import keeping SPV and eligibility, 900 W in the pen, trainer 0x0B):
    a 32 s straddle with a 3.8 s race side now keeps at most +9.7 kJ
    (2,812 W over the 3.6 s span the probe edits; was +23.9 kJ); with a
    7.8 s race side +18.7 kJ (was +19.6 kJ, the cap binds), 11.8 s
    +15.9 to +17.3 kJ and 15.8 s +12.3 kJ (the verified total binds there,
    unchanged). At the finish (R173a bound, 31.4 s straddle, 11.8 s race
    side) +17.6 kJ, unchanged. So R179 removes the short-race-side peak;
    the worst gun residual over the splits measured is +18.7 kJ (7.8 s
    race side), inside R140's bound."""

    GUN, FIN = 200.0, 1100.0

    def gun_ride(self, pre, after):
        def power(t):
            return 900 if self.GUN - pre <= t < self.GUN else 250
        up = {"tamper": A.drop_up(
            lambda t, p: self.GUN - pre - 1 <= t < self.GUN + after and
            A.is_checkpoint(p))}
        return A.ride([A.rider("A", power=power, up=up)], gun=self.GUN,
                      finish=self.FIN)

    def test_R179_short_race_side_import_is_a_mismatch(self):
        w = self.gun_ride(25, 2)
        r = w.receipt("A")
        bd = [b for b in r["boundaries"] if b["line"] == "start"][0]
        self.assertEqual(bd["seconds"], 32.0)
        self.assertEqual(bd["verdict"], srv.V_VERIFIED)
        self.assertTrue(r["eligibility"]["eligible"], r["eligibility"])
        a_us = S(self.GUN) + US // 10
        b_us = S(bd["to_d"] / 64) - US // 10
        joules = 23_857.0          # the audit's figure (6,528 W)
        r2 = edited_receipt(w, lambda s: set_feed(
            s, a_us, b_us, add_w=joules * US / (b_us - a_us)))
        bd2 = [b for b in r2["boundaries"] if b["line"] == "start"][0]
        self.assertEqual(bd2["verdict"], srv.V_MISMATCH)
        self.assertIn("straddle mismatch at the start line",
                      r2["eligibility"]["energy"])
        self.assertFalse(r2["eligibility"]["eligible"])
        self.assertFalse(r2["origin"]["scored_power_verified"])
        # Under the ceiling (2,000 W over the same span) it still passes.
        r3 = edited_receipt(w, lambda s: set_feed(s, a_us, b_us,
                                                  watts=2000))
        bd3 = [b for b in r3["boundaries"] if b["line"] == "start"][0]
        self.assertEqual(bd3["verdict"], srv.V_VERIFIED)
        self.assertTrue(r3["eligibility"]["eligible"], r3["eligibility"])

    def test_R179_side_cap_is_the_ceiling_over_the_race_side(self):
        j = srv._Judge.__new__(srv._Judge)
        j.p = srv.RacePolicy()
        bd = {"line": "start", "at": 10 * US,
              "_pb": SimpleNamespace(d=64 * 14)}
        # Offset 0: the point at device 14 s, so 4 s of race side.
        self.assertEqual(j.side_cap(bd, 0),
                         4 * j.p.boundary_ceiling_w)


# ── Re-check F1 / R180: an ambiguous first point leaves race time unjudged ─


def _start_row(r):
    return next((b for b in r["boundaries"] if b["line"] == "start"), None)


class R180AmbiguousFirstPoint(unittest.TestCase):
    """Re-check F1 (reproducers q04, q05): the chain's first kept point is
    ambiguous about the gun (lo < gun < hi), so it was neither the start
    straddle's near point nor a race point; the interval to the next point
    escaped coverage, the long-gap count and the straddle bounds, and the
    ride stayed eligible with +203 to +535 kJ scored in it. R180: that
    interval is the start straddle (R166: over 64 s it is "straddle too
    long", not eligible), and with no point certainly before the gun the
    time to the first point certainly after it is uncovered (R176)."""

    FIN = 1320.0
    DROP = [(0, 128.5), (129.2, 400)]

    def q04(self, gun, drops, policy=None):
        def pred(t, p):
            return A.is_checkpoint(p) and any(a <= t < b for a, b in drops)
        return A.ride([A.rider("A", power=lambda t: 250, connect_s=50.0,
                               up={"tamper": A.drop_up(pred)})],
                      gun=gun, finish=self.FIN, tail=400,
                      policy=policy).receipt("A")

    def assert_long_start_straddle(self, r, seconds):
        bd = _start_row(r)
        self.assertIsNotNone(bd)
        self.assertGreater(bd["seconds"], seconds)
        self.assertIn("straddle too long at the start line",
                      r["eligibility"]["energy"])
        self.assertFalse(r["eligibility"]["eligible"])

    def test_R180_ambiguous_first_point_is_the_start_straddle(self):
        """q04 b (gun 128.0 on the tick-128 checkpoint, then nothing to
        400 s), f (to 700 s) and h (to 1200 s): not eligible."""
        for until, seconds in ((400, 270), (700, 570), (1200, 1070)):
            with self.subTest(until=until):
                r = self.q04(128.0, [(0, 128.5), (129.2, until)])
                self.assert_long_start_straddle(r, seconds)
                # Gun to the first certainly-after point is uncovered.
                self.assertGreater(r["coverage"]["not_covered_s"],
                                   seconds)

    def test_R180_with_an_interior_gap(self):
        """q04 c: as b plus an interior gap; the shared budget holds the
        uncovered start and the gap once each."""
        r = self.q04(128.0, self.DROP + [(700, 980)])
        self.assert_long_start_straddle(r, 270)
        cov = r["coverage"]
        self.assertAlmostEqual(r["eligibility"]["excluded_s"],
                               cov["not_covered_s"] +
                               cov["long_gap_excluded_s"], delta=1.0)
        self.assertIn("long gaps: excluded time", r["eligibility"]["race"])

    def test_R180_controls_unchanged(self):
        """q04 d (the kept point certainly before the gun: already a long
        straddle), e (certainly after: a long gap, eligible under 300 s
        on the honest feed) and g (c at a 60 s threshold)."""
        d = self.q04(129.0, self.DROP)
        self.assert_long_start_straddle(d, 270)
        self.assertEqual(d["coverage"]["not_covered_s"], 0)
        e = self.q04(127.0, self.DROP)
        self.assertIsNone(_start_row(e))
        self.assertTrue(e["eligibility"]["eligible"], e["eligibility"])
        self.assertLess(e["coverage"]["not_covered_s"], 2)
        g = self.q04(128.0, self.DROP + [(700, 980)],
                     policy=srv.RacePolicy(eligibility_threshold_s=60))
        self.assertFalse(g["eligibility"]["eligible"])
        a = self.q04(128.0, [])
        self.assertTrue(a["eligibility"]["eligible"], a["eligibility"])
        self.assertTrue(a["origin"]["scored_power_verified"])

    def test_R180_relay_delay_makes_the_point_ambiguous(self):
        """q05: a 6 s up-link delay widens the placements, so the checkpoint
        kept before an off-grid gun is ambiguous about it."""
        for gun in (130.0, 133.0):
            with self.subTest(gun=gun):
                def pred(t, p):
                    return A.is_checkpoint(p) and (t < 128 or
                                                   130 <= t < 400)
                r = A.ride([A.rider("A", power=lambda t: 250, connect_s=50.0,
                                    up={"delay_s": 6.0,
                                        "tamper": A.drop_up(pred)})],
                           gun=gun, finish=self.FIN, tail=400).receipt("A")
                self.assert_long_start_straddle(r, 270)


class R183HonestLateJoiner(unittest.TestCase):
    """Round-2 re-check H1 (q13 h3/h4, q14), R183: an honest rider on a
    slow relay (3-6 s up-link delay) whose chain starts on a checkpoint
    ambiguous about the gun. With R180 alone the start straddle's race side
    ran from the gun at every offset; at the latest offsets it outgrew the
    straddle's own device interval and R101 put the largest excess at every
    offset: an honest "straddle mismatch at the start line". R183: the
    race side starts at max(gun, the near point placed at that offset)."""

    FIN = 1320.0

    def late_joiner(self, delay, gun, sprint):
        def power(t):
            return 900 if sprint and gun <= t < gun + 10 else 250
        pred = (lambda t, p: A.is_checkpoint(p) and t < 128.5)
        return A.ride([A.rider("A", power=power, connect_s=50.0,
                               up={"delay_s": delay,
                                   "tamper": A.drop_up(pred)})],
                      gun=gun, finish=self.FIN, tail=400).receipt("A")

    def test_R183_slow_relay_late_joiner_is_eligible(self):
        for delay, gun, sprint in ((3.0, 130.0, False), (3.0, 130.0, True),
                                   (4.0, 130.5, False), (6.0, 131.0, False),
                                   (6.0, 133.0, False)):
            with self.subTest(delay=delay, gun=gun, sprint=sprint):
                r = self.late_joiner(delay, gun, sprint)
                bd = _start_row(r)
                self.assertIsNotNone(bd)
                self.assertNotEqual(bd["verdict"], srv.V_MISMATCH)
                self.assertTrue(r["eligibility"]["eligible"],
                                r["eligibility"])

    @unittest.expectedFailure
    def test_R183_open_sprint_at_the_gun_on_a_4_to_6_s_relay(self):
        """OPEN (reported to the main session, not a reading taken here):
        a 900 W sprint from the gun on a 4 s or 6 s up-link delay is still
        a start straddle mismatch. Every placement is about 4.8 s wide, so
        R101 applies the largest race-side excess at every offset; at the
        late offsets the whole 8 s interval maps into the sprint (7,200 J
        against 5,678 J verified at 4 s). The same ride with nothing
        dropped (a certainly-before near point) already fails at 4 s on
        3f801886, so the cause is R101 at the gun under a slow relay, not
        R180; R180 extends it to the 6 s case (eligible on 3f801886
        because the ambiguous interval went unjudged)."""
        for delay, gun in ((4.0, 130.5), (6.0, 131.0)):
            r = self.late_joiner(delay, gun, True)
            self.assertTrue(r["eligibility"]["eligible"], r["eligibility"])

    def test_R183_bypass_probes_stay_not_eligible(self):
        """q13 t3: the ambiguous first point then a 60 s straddle (inside
        R166) with 1,000 W scored in it: not eligible."""
        def pred(t, p):
            return A.is_checkpoint(p) and (t < 128.5 or 129.2 <= t < 185)
        w = A.ride([A.rider("A", power=lambda t: 250, connect_s=50.0,
                            up={"tamper": A.drop_up(pred)})],
                   gun=128.0, finish=self.FIN, tail=400)
        r = edited_receipt(w, lambda s: set_feed(s, S(129), S(183),
                                                 watts=1000))
        self.assertFalse(r["eligibility"]["eligible"])
        self.assertIn("straddle mismatch at the start line",
                      r["eligibility"]["energy"])

    def test_R183_no_session_names_a_reason(self):
        """An entrant with no verified session (here an unproven pen
        refusal, R181) is not eligible with named reasons."""
        pki = sim.make_pki()
        ch = pv.Channel(1000, 0x11, 5)
        s = srv.RaceServer(srv.RaceConfig("race-1"), [srv.EntrantConfig(
            "A", b"\x01" * 16, ch, srv.FeedInput("feed-A"))],
            trust_ctx=pki.context())
        now = 10 * US
        s.handle_line("connA", json.dumps({
            "rec": "hello", "v": 1, "role": "provenance",
            "token": (b"\x01" * 16).hex(), "relay": "x"}), now)
        s.poll(now)
        st = s.entrants["A"]
        d = pv.p256.generate_private_key()
        import gen_provenance_vectors as g1
        cert = pv.Certificate(
            assurance=0, issuer_key_id=pv.key_id(pki.batch.public_key),
            manufacturer_id=pki.mfr, model=0x0102, hw_revision=3,
            profiles=0b001, serial=8, issue_date=g1.ISSUE_DAY,
            equipment_type=pv.CLASS_TRAINER,
            public_key=pv.compressed_of(d)).signed_by(pki.batch_d).encode()
        s._on_cert(st, cert, now)
        rc = s.receipt("A", now)
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertIn("certificate refused (unproven)",
                      rc["eligibility"]["chain"])
        self.assertIn("no verified session", rc["eligibility"]["race"])


# ── Audit LOWs taken in the fix package ────────────────────────────────────


class LowStatusOnResend(unittest.TestCase):
    """A NOT_HELD or RATE_LIMITED (255) status answering a RESEND for a
    certificate or statement used to jump the partial to its RESEND cap:
    an unauthenticated status ended the repair early. It no longer does
    (no status authenticates, 12.3.5)."""

    def _server_with_resend(self, kind):
        s, _out, now = _two_entrants()
        st = s.entrants["A"]
        key = (kind, 0)
        p = srv.Partial(kind, 0, first_seen=now, last_seen=now)
        p.parts[0] = pv.split_object(pv.KIND_CERT, 0, 0, bytes(
            pv.CERT_LEN))[0][2:] if kind == pv.KIND_CERT else bytes(6)
        st.partials[key] = p
        req = s._request(st, pv.OP_RESEND, pv.Resend(
            kind, 0, 0, 0b10, 0).payload(), "resend", now)
        req.partial = key
        return s, st, p, req, now

    def test_LOW_a_status_never_jumps_a_certificate_to_its_cap(self):
        for status, detail in ((pv.STATUS_NOT_SUPPORTED, pv.DETAIL_NOT_HELD),
                               (pv.STATUS_RATE_LIMITED, 255)):
            with self.subTest(status=status):
                s, st, p, req, now = self._server_with_resend(pv.KIND_CERT)
                s._status(st, pv.StatusFrame(
                    status, (pv.OP_RESEND << 4) | req.tid, detail), now)
                self.assertEqual(p.resends, 0)


class LowRelayLines(unittest.TestCase):
    """The relay raised RecursionError on a deeply nested server line, and
    its socket reader held an unterminated line without bound."""

    def setUp(self):
        self.out = []
        self.link = sim.SimLink(pv.Channel(7, 0x0B, 5))
        self.relay = relay.Relay(bytes(16), self.link, self.out.append,
                                 None, clock=lambda: 1)

    def test_LOW_deeply_nested_line_is_malformed(self):
        self.relay.handle_server_line("[" * 4000)        # RecursionError
        self.relay.handle_server_line("[" * 100_000)     # over the bound
        self.assertEqual(self.relay.stats.malformed, 2)

    def test_LOW_reader_bounds_an_unterminated_line(self):
        good = pv.format_record(pv.Sent(1, "acked", 0)).encode()
        chunks = [b"x" * 4096] * 50 + [b"\n" + good + b"\n"]

        class Sock:
            def recv(self, n):
                return chunks.pop(0) if chunks else b""
        got = []
        relay._reader(Sock(), got.append)
        # The 200 KiB unterminated line is skipped to its newline; the
        # next record still arrives.
        self.assertEqual(got, [good.rstrip(b"\n"), None])

    def test_LOW_reader_drops_an_over_long_terminated_line(self):
        good = pv.format_record(pv.Sent(1, "acked", 0)).encode()
        chunks = [b"y" * 5000 + b"\n" + good + b"\n"]

        class Sock:
            def recv(self, n):
                return chunks.pop(0) if chunks else b""
        got = []
        relay._reader(Sock(), got.append)
        self.assertEqual(got, [good.rstrip(b"\n"), None])


class LowNamedPolicyValues(unittest.TestCase):
    """The bare literals the audit listed in ant_race_server.py are named
    RacePolicy fields, with their values unchanged."""

    NAMED = {"line_silence_t_multiple": 2, "retry_round_trips": 2,
             "retry_margin_s": 2, "resend_estimate_frames": 3,
             "resend_early_lead_frames": 2, "resend_drain_round_trips": 2,
             "open_lost_retry_s": 2.0, "open_timeout_round_trips": 4,
             "opens_in_flight_max": 3, "status_open_wait_min_s": 2,
             "status_fetch_wait_s": 3, "status_cert_wait_s": 3,
             "dense_finish_t_multiple": 2,
             "decisive_straddle_t_multiple": 2,
             "g_sched_default_ms": 1250, "consistency_slack_s": 1}

    def test_LOW_named_fields_keep_their_values(self):
        p = srv.RacePolicy()
        obj = p.to_obj()
        for k, v in self.NAMED.items():
            self.assertEqual(getattr(p, k), v, k)
            self.assertEqual(obj[k], v, k)
        self.assertEqual(p.retry_floor_us(250_000), 2 * 250_000 + 2 * US)
        self.assertEqual(p.g_sched_us(0x77, "instantaneous"), 1250 * 1000)

    def test_LOW_no_bare_round_trip_literal_is_left(self):
        with open(srv.__file__, encoding="utf-8") as f:
            src = f.read()
        for bare in ("2 * st.rt_us", "4 * st.rt_us", "retry_s=2)",
                     "max(wait, 2)", "len(opening) >= 3",
                     "first_pass_frames >= 3", "behind[0] >= 2",
                     "(devtype, method), 1250)"):
            self.assertNotIn(bare, src)


if __name__ == "__main__":
    unittest.main()
