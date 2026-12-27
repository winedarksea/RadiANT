# SPDX-License-Identifier: Apache-2.0
"""Exercise a certified scale through the relay and race server."""

import collections
import os
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_weight as weight  # noqa: E402
import ant_race_relay as relay  # noqa: E402
import ant_race_server as srv  # noqa: E402
import ant_race_sim as sim  # noqa: E402


class TestScaleRelay(unittest.TestCase):
    def test_weight_only_display_and_provenance_forwarding(self):
        ch = relay.parse_chan("0x77:42", 0).channel
        link = sim.SimLink(ch)
        now, sent, server, scorer = [0], [], [], []
        relay.Relay(bytes(16), link, server.append, scorer.append,
                    clock=lambda: now[0])
        weight_page = bytes.fromhex("01 ff ff 0a ff ff 4c 1d")
        link.on_broadcast(ch, weight_page)
        link.on_broadcast(ch, weight_page)
        link.attempt(sent.append, lambda _: False, 0)
        self.assertEqual(sent, [bytes.fromhex("3a ff ff 80 ff 00 00 00")])
        self.assertFalse(link.q)
        link.on_broadcast(ch, bytes.fromhex("02 01 00 ff 00 00 00 00"))
        link.on_broadcast(ch, bytes([pv.PAGE_SESSION]) + bytes(7))
        self.assertFalse(server)
        self.assertFalse(scorer)
        link.on_broadcast(ch, bytes([pv.PAGE_TRANSFER]) + bytes(7))
        self.assertEqual(pv.parse_record(server[0]).ch, ch)
        now[0] += relay.SCALE_WAKE_GAP_MS
        link.on_broadcast(ch, weight_page)
        self.assertEqual(len(link.q), 1)


class TestRaceWeighIn(unittest.TestCase):
    def setUp(self):
        self.build()

    def build(self, held_list=False, **policy):
        """The scale, server and relay under a fresh run-time PKI whose
        policy takes `policy` (make_pki keywords). `held_list`: the trust
        context holds a sequence-1 revocation list naming another key."""
        self.ch = pv.Channel(42, relay.SCALE_TYPE, 5)
        pki = sim.make_pki(classes=(pv.CLASS_TRAINER, pv.CLASS_WEIGHT_SCALE),
                           **policy)
        ident = pki.device(self.ch.channel_id(), pv.NO_SIBLING,
                           equipment=pv.CLASS_WEIGHT_SCALE)
        other = pv.key_fingerprint(pki.device().certificate.public_key)
        self.pki, self.ident = pki, ident
        self.ctx = pki.context(revoke=[(pv.REVOKE_FINGERPRINT,
                                        sim.UNIX_AT_ZERO + 10 ** 6, other)]
                               if held_list else ())
        self.scale = weight.WeightScaleModel(ident)
        self.scale.zero(0)
        self.scale.step_on(7500, 2 * 64)
        self.scale.set_stable(True, 2 * 64)
        self.scale.wake(2 * 64)
        self.entrant = srv.EntrantConfig("E1", bytes(16), pv.Channel(7, 0x0B, 5),
                                         srv.FeedInput("scorer"), scale_channel=self.ch)
        self.outgoing, self.incoming = collections.deque(), collections.deque()
        self.now = 5 * srv.US
        self.server = srv.RaceServer(
            srv.RaceConfig("race", weigh_in_window_us=(srv.US, 40 * srv.US)),
            [self.entrant], trust_ctx=self.ctx,
            emit=lambda _, line: self.outgoing.append(line),
            policy=srv.RacePolicy(sessions_per_entrant=0))
        # Prevent the independent power channel's probe from taking slots in
        # this test's one-channel simulated radio.
        self.server.entrants["E1"].cert_wanted = False
        self.link = sim.SimLink(self.ch)
        self.relay = relay.Relay(self.entrant.token, self.link, self.incoming.append,
                                 clock=lambda: self.now // 1000)
        self.relay.hello_server()

    def fetch(self):
        nonce = self.server.request_weigh_in("E1", self.now)
        self.link.on_broadcast(self.ch, bytes.fromhex("01 ff ff 0a ff ff 4c 1d"))
        self.on_air, self.active, self.request_frames = collections.deque(), [], []
        self.gap_dropped = False
        for slot in range(128):
            while self.incoming:
                self.server.handle_line("relay", self.incoming.popleft(), self.now)
            if self.server.weigh_in_receipt("E1") is not None:
                break
            self.server.poll(self.now)
            while self.outgoing:
                self.relay.handle_server_line(self.outgoing.popleft())
            self.link.attempt(self.receive, lambda _: False, self.now / srv.US)
            if slot % 2 == 1 and self.on_air:
                page = self.on_air.popleft()
                f = pv.decode_response_frame(page)
                if f.kind == pv.KIND_STATEMENT and f.index == 4 and not self.gap_dropped:
                    self.gap_dropped = True
                else:
                    self.link.on_broadcast(self.ch, page)
            self.now += srv.US // 4
        return nonce, self.server.weigh_in_receipt("E1")

    def receive(self, page):
        if page == relay.SCALE_NO_PROFILE:
            return
        f = pv.decode_request_frame(page)
        self.request_frames.append(page)
        if len(self.request_frames) != f.count:
            return
        op, _, payload = pv.join_request(self.request_frames)
        self.request_frames.clear()
        if op == pv.OP_GET_CERT:
            self.active = pv.split_object(pv.KIND_CERT, 0, 0,
                                          self.scale.identity.cert_bytes)
        elif op == pv.OP_GET_STATEMENT:
            nonce = pv.decode_get_statement_payload(payload)
            obj = self.scale.request_statement(nonce, self.now * 64 // srv.US)
            self.active = self.scale.statement_frames(obj, toggle=1)
        elif op == pv.OP_RESEND:
            want = pv.Resend.decode(payload)
            self.on_air.extend(frame for i, frame in enumerate(self.active)
                               if want.mask & (1 << i))
            return
        else:
            self.fail(f"unexpected scale request {op}")
        self.on_air.extend(self.active)

    def challenge(self):
        """Request a weigh-in with the certificate already held; the
        statement request has gone out. Returns the genuine statement."""
        self.server.scales["E1"].cert = self.ident.certificate
        self.server.scales["E1"].cert_bytes = self.ident.cert_bytes
        nonce = self.server.request_weigh_in("E1", self.now)
        while self.incoming:
            self.server.handle_line("relay", self.incoming.popleft(), self.now)
        self.server.poll(self.now)
        self.now += 2 * srv.US           # the last frame's wait
        self.server.poll(self.now)
        return self.scale.request_statement(nonce, self.now * 64 // srv.US)

    def deliver(self, obj, toggle=1):
        """Send one statement through the relay; the P-256 checks it cost."""
        with patch.object(pv, "verify", wraps=pv.verify) as verify:
            for page in self.scale.statement_frames(obj, toggle=toggle):
                self.link.on_broadcast(self.ch, page)
            while self.incoming:
                self.server.handle_line("relay", self.incoming.popleft(),
                                        self.now)
        return verify.call_count

    def weigh_again(self):
        """The rider steps off and on: a new reading, the scale awake."""
        at = self.now * 64 // srv.US
        self.scale.step_off(at)
        self.scale.step_on(7500, at)
        self.scale.set_stable(True, at)
        self.scale.wake(at)

    @staticmethod
    def forged(obj, i):
        return obj[:-1] + bytes([obj[-1] ^ (i + 1)])

    def test_a_failed_statement_costs_one_check_per_challenge(self):
        """An invalid statement sent again and again is checked once, and
        a valid one after it is still accepted."""
        good = self.challenge()
        bad = self.forged(good, 0)
        self.assertEqual([self.deliver(bad) for _ in range(5)],
                         [1, 0, 0, 0, 0])
        self.assertIsNone(self.server.weigh_in_receipt("E1"))
        self.assertGreater(self.deliver(good), 0)
        self.assertTrue(self.server.weigh_in_receipt("E1")["verified"])

    def test_distinct_failed_statements_are_capped_per_challenge(self):
        """Different invalid statements stop being checked at the cap, the
        valid one included; the next challenge starts afresh."""
        good = self.challenge()
        cost = [self.deliver(self.forged(good, i))
                for i in range(srv.SCALE_FAILED_MAX + 4)]
        self.assertEqual(cost, [1] * srv.SCALE_FAILED_MAX + [0] * 4)
        self.assertEqual(self.deliver(good), 0)
        self.assertIsNone(self.server.weigh_in_receipt("E1"))
        self.assertEqual(self.server.receipt("E1")["scale_counts"]
                         ["weigh_in_unchecked"], 5)
        self.now = self.server.scales["E1"].deadline_us + 1
        self.server.race.weigh_in_window_us = (srv.US, 400 * srv.US)
        self.weigh_again()
        good = self.challenge()
        self.assertGreater(self.deliver(good), 0)
        self.assertTrue(self.server.weigh_in_receipt("E1")["verified"])

    def test_forgeries_that_fit_the_air_do_not_lock_the_scale_out(self):
        """As many forged statements as a 4 Hz channel carries during one
        challenge leave the genuine one accepted."""
        good = self.challenge()
        for i in range(srv.SCALE_EXCHANGE_TIMEOUT_S * 4 //
                       srv.EXPECTED_FRAMES["plain"]):
            self.assertEqual(self.deliver(self.forged(good, i)), 1)
        self.assertGreater(self.deliver(good), 0)
        self.assertTrue(self.server.weigh_in_receipt("E1")["verified"])

    def test_a_new_challenge_gets_a_fresh_certificate_budget(self):
        """Failed certificates in one challenge neither use up the chain
        checks of the next nor time it out."""
        self.server.race.weigh_in_window_us = (srv.US, 400 * srv.US)
        self.server.request_weigh_in("E1", self.now)
        scale = self.server.scales["E1"]
        cert = self.ident.cert_bytes
        for i in range(srv.RacePolicy().cert_checks_per_fetch + 1):
            self.server._on_cert(scale, self.forged(cert, i), self.now)
        self.assertEqual(scale.stats["cert_unchecked"], 1)
        self.now += 120 * srv.US
        self.weigh_again()
        _nonce, reading = self.fetch()
        self.assertIsNotNone(reading)
        self.assertTrue(reading["verified"], reading)

    def test_signed_weight_with_loss_and_platform_weight(self):
        nonce, reading = self.fetch()
        self.assertTrue(self.gap_dropped)
        self.assertGreater(self.server.scales["E1"].stats["resends"], 0)
        self.assertTrue(reading["verified"], reading)
        self.assertEqual(reading["nonce"], nonce.hex())
        self.assertEqual(reading["weight_kg"], 75)

        race = {"race": "race", "entrant": "E1", "preliminary": False,
                "eligibility": {"eligible": True},
                "origin": {"scored_power_verified": True},
                "decisive": [{"verdict": srv.V_VERIFIED, "verified_j": 4800,
                              "seconds": 16}]}
        # Receipts for a time after the server clock are previews: a final
        # one latches nothing (R157), so each input change shows.
        ahead = self.server.now + 1
        with patch.object(self.server, "receipt", return_value=race):
            claim = self.server.wkg_receipt("E1", now=ahead)
            self.assertEqual(claim["verdict"], srv.WKG_CALCULATED)
            self.assertEqual(claim["w_per_kg"], 4.0)
            self.server.record_platform_weight("E1", 6500)
            claim = self.server.wkg_receipt("E1", now=ahead)
            self.assertEqual(claim["verdict"], srv.WKG_BELOW)
            self.assertEqual((claim["weight_kg"], claim["platform_weight_kg"]), (75, 65))
            self.server.record_platform_weight("E1", 7500)
            self.assertEqual(self.server.wkg_receipt("E1", now=ahead)["verdict"],
                             srv.WKG_VERIFIED)
            self.server.race.weigh_in_window_us = (0, 1)
            self.assertEqual(self.server.wkg_receipt("E1", now=ahead)["verdict"],
                             srv.WKG_UNVERIFIED)
            self.server.race.weigh_in_window_us = (0, 40 * srv.US)
            race["origin"]["scored_power_verified"] = False
            self.assertEqual(self.server.wkg_receipt("E1", now=ahead)["verdict"],
                             srv.WKG_UNVERIFIED)
            race["origin"]["scored_power_verified"] = True
            # Served at the server clock after the race ended and the
            # weigh-in window closed it is final and latches.
            self.server._clock(40 * srv.US)
            self.server.race.end_us = self.server.now
            claim = self.server.wkg_receipt("E1")
            self.assertEqual(claim["verdict"], srv.WKG_VERIFIED)
            self.server.record_platform_weight("E1", 6500)
            self.assertEqual(self.server.wkg_receipt("E1"), claim)

    def test_policy_excluded_scale_supplies_no_wkg(self):
        """A signed weigh-in from a scale the race policy excludes is
        authenticated but never verified, and the W/kg receipt says why
        (reviewer 2026-12-05): the competition eligibility of 12.2.9
        applies to the scale as it does to the power device."""
        cases = (({"firmware_blocklist": (sim.g1.FIRMWARE.encode(),)},
                  sim.trust.E_FIRMWARE),
                 ({"min_assurance": 1}, sim.trust.E_ASSURANCE),
                 ({"min_sequence": 1}, sim.trust.E_STALE))
        race = {"race": "race", "entrant": "E1", "preliminary": False,
                "eligibility": {"eligible": True},
                "origin": {"scored_power_verified": True},
                "decisive": [{"verdict": srv.V_VERIFIED, "verified_j": 4800,
                              "seconds": 16}]}
        for policy, reason in cases:
            with self.subTest(policy=policy):
                self.build(**policy)
                _nonce, reading = self.fetch()
                self.assertTrue(reading["authenticated"], reading)
                self.assertFalse(reading["verified"], reading)
                self.assertIn(reason, reading["reasons"])
                with patch.object(self.server, "receipt", return_value=race):
                    claim = self.server.wkg_receipt("E1")
                    early = self.server.wkg_receipt("E1", now=0)
                self.assertEqual(claim["verdict"], srv.WKG_UNVERIFIED, claim)
                self.assertIn(reason, claim["weigh_in_reasons"])
                # A receipt for a time before the weigh-in names no reasons.
                self.assertNotIn("weigh_in_reasons", early)

    FINAL_RACE = {"race": "race", "entrant": "E1", "preliminary": False,
                  "eligibility": {"eligible": True},
                  "origin": {"scored_power_verified": True},
                  "windows": [{"verdict": srv.V_VERIFIED, "verified_j": 2400,
                               "seconds": 16}],
                  "decisive": [{"verdict": srv.V_VERIFIED, "verified_j": 4800,
                                "seconds": 16}]}

    def revoke_scale(self, effective_s):
        """Apply a sequence-2 list revoking the scale's key from server time
        `effective_s` (the sequence-1 list was held at intake)."""
        fp = pv.key_fingerprint(self.ident.certificate.public_key)
        lst = pv.RevocationList(
            self.pki.mfr, 2, sim.UNIX_AT_ZERO,
            pv.key_id(pv.compressed_of(self.pki.root_d)),
            (pv.RevocationEntry(pv.REVOKE_FINGERPRINT,
                                sim.UNIX_AT_ZERO + effective_s, fp),)
        ).signed_by(self.pki.root_d)
        out = self.ctx.apply_revocations([lst.encode()], now=sim.UNIX_AT_ZERO)
        self.assertTrue(out[0].accepted, out)

    def test_revocation_effective_by_the_weigh_in_blocks_wkg(self):
        """Review finding 3: a revocation learned after intake, effective
        by the time of the weigh-in, withdraws it at adjudication; one
        effective later leaves the earlier reading verified."""
        for effective_s, verdict in ((1, srv.WKG_UNVERIFIED),
                                     (1000, srv.WKG_CALCULATED)):
            with self.subTest(effective_s=effective_s):
                self.build(min_sequence=1, held_list=True)
                _nonce, reading = self.fetch()
                self.assertTrue(reading["verified"], reading)
                self.revoke_scale(effective_s)
                with patch.object(self.server, "receipt",
                                  return_value=self.FINAL_RACE):
                    claim = self.server.wkg_receipt("E1")
                self.assertEqual(claim["verdict"], verdict, claim)
                if verdict == srv.WKG_UNVERIFIED:
                    self.assertEqual(claim["reason"], "weigh-in scale revoked")
                    self.assertIn(sim.trust.R_REVOKED_KEY,
                                  claim["weigh_in_reasons"])
                else:
                    self.assertEqual(claim["w_per_kg"], 4.0)

    def test_final_wkg_receipt_latches(self):
        """The first final W/kg receipt is served from then on (R157): a
        revocation learned after it, or a later platform weight, changes
        nothing; the revocation is noted once."""
        self.build(min_sequence=1, held_list=True)
        _nonce, reading = self.fetch()
        self.assertTrue(reading["verified"], reading)
        self.server._clock(40 * srv.US)          # the window has closed
        self.server.race.end_us = self.server.now
        with patch.object(self.server, "receipt",
                          return_value=self.FINAL_RACE):
            claim = self.server.wkg_receipt("E1")
            self.assertEqual(claim["verdict"], srv.WKG_CALCULATED)
            self.assertFalse(claim["preliminary"])
            self.revoke_scale(1)
            self.server.record_platform_weight("E1", 6500)
            self.assertEqual(self.server.wkg_receipt("E1"), claim)
            self.assertEqual(self.server.wkg_receipt("E1"), claim)
            # Another interval is its own receipt, first served now: the
            # revocation, learned before it, applies to it.
            other = self.server.wkg_receipt("E1", kind="windows")
        self.assertEqual(other["reason"], "weigh-in scale revoked")
        notes = [n for n in self.server.entrants["E1"].notes
                 if n[1] == "revocation learned after final W/kg receipt; "
                 "not applied (R157)"]
        self.assertEqual(len(notes), 1)
        self.assertEqual(notes[0][2], ("decisive", 0))

    def test_wkg_receipt_before_final_does_not_latch(self):
        """Neither a preliminary race receipt nor one served before the
        race ended latches the W/kg receipt: a revocation learned after
        either still applies."""
        self.build(min_sequence=1, held_list=True)
        self.fetch()
        self.server._clock(40 * srv.US)          # the window has closed
        race = dict(self.FINAL_RACE, preliminary=True)
        self.server.race.end_us = self.server.now
        with patch.object(self.server, "receipt", return_value=race):
            first = self.server.wkg_receipt("E1")
        self.assertEqual(first["reason"], "race interval power is not verified")
        self.server.race.end_us = None
        with patch.object(self.server, "receipt",
                          return_value=self.FINAL_RACE):
            self.assertEqual(self.server.wkg_receipt("E1")["verdict"],
                             srv.WKG_CALCULATED)
        self.assertEqual(self.server.entrants["E1"].final_wkg, {})
        self.server.race.end_us = self.server.now
        self.revoke_scale(1)
        with patch.object(self.server, "receipt",
                          return_value=self.FINAL_RACE):
            claim = self.server.wkg_receipt("E1")
        self.assertEqual(claim["reason"], "weigh-in scale revoked")

    def test_a_final_wkg_latch_is_never_replaced(self):
        """A W/kg receipt for an earlier final time (at or after the race
        end, before the first one served) returns the latched receipt; it
        neither recomputes under a later revocation nor replaces it."""
        self.build(min_sequence=1, held_list=True)
        self.fetch()
        server = self.server
        server._clock(40 * srv.US + 3 * srv.US)
        end = server.now - 2 * srv.US
        server.race.end_us = end
        with patch.object(server, "receipt", return_value=self.FINAL_RACE):
            first = server.wkg_receipt("E1")
            self.revoke_scale(1)
            self.assertEqual(server.wkg_receipt("E1", now=end), first)
            self.assertEqual(server.wkg_receipt("E1"), first)
        self.assertEqual(server.entrants["E1"].final_wkg[("decisive", 0)][0],
                         end)

    def test_wkg_stays_preliminary_while_the_window_is_open(self):
        """Review 2026-12-09 P2: a final race receipt does not make the
        W/kg receipt final while the league still accepts weigh-ins. An
        interval queried before a valid in-window weigh-in is not latched
        as unverified: afterwards it and another interval both use the
        reading. Once the window closes the receipt latches, and a later
        revocation is only noted (R157)."""
        self.build(min_sequence=1, held_list=True)
        server = self.server
        server._clock(self.now)
        server.race.end_us = server.now
        with patch.object(server, "receipt", return_value=self.FINAL_RACE):
            early = server.wkg_receipt("E1")
            self.assertEqual(early["verdict"], srv.WKG_UNVERIFIED)
            self.assertTrue(early["preliminary"])
            self.assertEqual(server.entrants["E1"].final_wkg, {})
            _nonce, reading = self.fetch()
            self.assertTrue(reading["verified"], reading)
            first = server.wkg_receipt("E1")
            other = server.wkg_receipt("E1", kind="windows")
            for claim in (first, other):
                self.assertEqual(claim["verdict"], srv.WKG_CALCULATED, claim)
                self.assertTrue(claim["preliminary"])
                self.assertEqual(claim["weight_kg"], 75)
            self.assertEqual(first["weigh_in_at_us"], other["weigh_in_at_us"])
            self.assertEqual(server.entrants["E1"].final_wkg, {})
            # The window closes: the receipt is final and latches.
            server._clock(40 * srv.US)
            final = server.wkg_receipt("E1")
            self.assertFalse(final["preliminary"])
            self.assertEqual(final["verdict"], srv.WKG_CALCULATED)
            self.assertIn(("decisive", 0), server.entrants["E1"].final_wkg)
            with self.assertRaises(ValueError):
                server.request_weigh_in("E1", server.now)
            self.revoke_scale(1)
            server.record_platform_weight("E1", 6500)
            server._clock(60 * srv.US)
            self.assertEqual(server.wkg_receipt("E1"), final)
        notes = [n for n in server.entrants["E1"].notes
                 if n[1] == "revocation learned after final W/kg receipt; "
                 "not applied (R157)"]
        self.assertEqual(len(notes), 1)

    def test_wkg_waits_for_a_weigh_in_in_flight_at_the_window_end(self):
        """A request issued inside the window may still deliver its
        reading at the window's end (its deadline, which the window end
        caps): until that deadline passes, the W/kg receipt stays
        preliminary and nothing latches; a reading taken then counts."""
        self.build(min_sequence=1, held_list=True)
        server = self.server
        server._clock(39 * srv.US)
        server.race.end_us = server.now
        server.request_weigh_in("E1", server.now)
        self.assertEqual(server.scales["E1"].deadline_us, 40 * srv.US)
        with patch.object(server, "receipt", return_value=self.FINAL_RACE):
            server._clock(40 * srv.US)
            pending = server.wkg_receipt("E1")
            self.assertTrue(pending["preliminary"])
            self.assertEqual(server.entrants["E1"].final_wkg, {})
            # Past the deadline the request can no longer deliver.
            server._clock(40 * srv.US + 1)
            claim = server.wkg_receipt("E1")
            self.assertFalse(claim["preliminary"])
            self.assertEqual(claim["verdict"], srv.WKG_UNVERIFIED)
            self.assertIn(("decisive", 0), server.entrants["E1"].final_wkg)

        # A reading delivered at the window's end: during its intake the
        # receipt is still preliminary; after it, the reading counts.
        req, got = self.weigh_in_times()
        self.build(min_sequence=1, held_list=True)
        server = self.server
        server.race.weigh_in_window_us = (srv.US, got)
        server.race.end_us = 0
        seen = []
        intake = server._on_weigh_in

        def watch(scale, obj, now):
            seen.append((server.now, server.wkg_receipt("E1")))
            intake(scale, obj, now)

        with patch.object(server, "receipt", return_value=self.FINAL_RACE), \
                patch.object(server, "_on_weigh_in", side_effect=watch):
            _nonce, reading = self.fetch()
            self.assertTrue(reading["verified"], reading)
            self.assertEqual(server.scales["E1"].accepted.issued_at_us, req)
            self.assertEqual(seen[-1][0], got)
            self.assertTrue(seen[-1][1]["preliminary"])
            self.assertEqual(server.entrants["E1"].final_wkg, {})
            claim = server.wkg_receipt("E1")
        self.assertFalse(claim["preliminary"])
        self.assertEqual(claim["verdict"], srv.WKG_CALCULATED)
        self.assertEqual(claim["weigh_in_at_us"], req)

    def test_the_latch_starts_no_earlier_than_the_weigh_in(self):
        """Review of 3532aa9b: the race ends at 5 s, the weigh-in is
        requested at 9 s (its reading's own request later still), the
        window closes at 40 s. The latch starts at the reading's request,
        so a receipt for 6 s, before any weigh-in, is computed: no
        weigh-in, not the latched reading."""
        self.build()
        server = self.server
        server.race.end_us = 5 * srv.US
        self.now = 9 * srv.US
        _nonce, reading = self.fetch()
        self.assertTrue(reading["verified"], reading)
        acc = server.scales["E1"].accepted
        self.assertGreater(acc.issued_at_us, 9 * srv.US)
        server._clock(40 * srv.US)
        with patch.object(server, "receipt", return_value=self.FINAL_RACE):
            final = server.wkg_receipt("E1")
            early = server.wkg_receipt("E1", now=6 * srv.US)
            again = server.wkg_receipt("E1", now=acc.issued_at_us)
        self.assertEqual(final["verdict"], srv.WKG_CALCULATED)
        self.assertEqual(server.entrants["E1"].final_wkg[("decisive", 0)][0],
                         acc.issued_at_us)
        self.assertEqual(early["verdict"], srv.WKG_UNVERIFIED, early)
        self.assertIsNone(early["weight_kg"])
        self.assertNotIn("weigh_in_at_us", early)
        self.assertEqual(again, final)

    def test_a_later_request_that_times_out(self):
        """A request that never delivers moves the latch to its time and
        leaves the earlier unverified reading's reasons in the receipt."""
        self.build(min_sequence=1)
        server = self.server
        server.race.end_us = 5 * srv.US
        _nonce, reading = self.fetch()
        self.assertFalse(reading["verified"], reading)
        server._clock(30 * srv.US)
        server.request_weigh_in("E1", server.now)
        self.assertIsNone(server.weigh_in_receipt("E1"))
        server._clock(40 * srv.US + 1)       # past its deadline
        with patch.object(server, "receipt", return_value=self.FINAL_RACE):
            claim = server.wkg_receipt("E1")
        self.assertFalse(claim["preliminary"])
        self.assertIn(sim.trust.E_STALE, claim["weigh_in_reasons"])
        self.assertEqual(server.entrants["E1"].final_wkg[("decisive", 0)][0],
                         30 * srv.US)

    def test_wkg_without_a_window_is_final_with_the_race(self):
        """With no league window no weigh-in can be requested or count,
        so the W/kg receipt is final (unverified) with the race receipt."""
        self.build()
        server = self.server
        server.race.weigh_in_window_us = None
        server._clock(self.now)
        server.race.end_us = server.now
        with patch.object(server, "receipt", return_value=self.FINAL_RACE):
            claim = server.wkg_receipt("E1")
        self.assertFalse(claim["preliminary"])
        self.assertEqual(claim["verdict"], srv.WKG_UNVERIFIED)
        self.assertIn(("decisive", 0), server.entrants["E1"].final_wkg)

    def weigh_in_times(self):
        """(request, arrival) server times of this fixture's weigh-in, from
        a pilot run (the simulated transfer is deterministic)."""
        self.build(min_sequence=1, held_list=True)
        self.fetch()
        acc = self.server.scales["E1"].accepted
        return acc.issued_at_us, acc.received_at_us

    def test_weigh_in_time_is_its_request(self):
        """Review of finding 3: trust is judged at the weigh-in's time, its
        request, not at the reading's later arrival, at intake and at
        adjudication alike. A revocation effective between request and
        arrival keeps the reading whenever it is learned; one effective by
        the request withdraws it (at intake if known then)."""
        req, got = self.weigh_in_times()
        mid_s = (req + got) // 2 // srv.US
        self.assertLess(req // srv.US, mid_s)               # precondition
        self.assertLessEqual(mid_s * srv.US, got)
        cases = ((mid_s, True, srv.WKG_CALCULATED),
                 (mid_s, False, srv.WKG_CALCULATED),
                 (req // srv.US, True, None),
                 (req // srv.US, False, srv.WKG_UNVERIFIED))
        for effective_s, before, verdict in cases:
            with self.subTest(effective_s=effective_s, before_intake=before):
                self.build(min_sequence=1, held_list=True)
                if before:
                    self.revoke_scale(effective_s)
                self.fetch()
                acc = self.server.scales["E1"].accepted
                if verdict is None:
                    # Known at intake and effective by the request: the
                    # reading is refused there (untrusted).
                    self.assertIsNone(acc)
                    continue
                self.assertEqual((acc.issued_at_us, acc.received_at_us),
                                 (req, got))
                if not before:
                    self.revoke_scale(effective_s)
                with patch.object(self.server, "receipt",
                                  return_value=self.FINAL_RACE):
                    claim = self.server.wkg_receipt("E1")
                self.assertEqual(claim["verdict"], verdict, claim)
                if verdict == srv.WKG_CALCULATED:
                    self.assertEqual(claim["weigh_in_at_us"], req)
                else:
                    self.assertEqual(claim["reason"], "weigh-in scale revoked")
