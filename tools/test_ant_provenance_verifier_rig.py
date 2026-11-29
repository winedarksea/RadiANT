# SPDX-License-Identifier: Apache-2.0
"""Session-level tests of the provenance verifier (package 4b-verifier) on
the rig (tools/ant_provenance_rig.py): the model device with package
4b-device's session layer (tools/ant_provenance_session.py), a lossy
carriage and an untrusted relay. They are the cross-check of the verifier
against the real device session side.

Two halves, the two goal gates this package owns:

  * TOLERANT OF REAL LOSS: scattered 5 to 8 %, clustered at channel
    crossings (ADR 0024) and on a sprint end and a coast, over randomised
    schedules and at least 20 ride-hours: an honest ride never spends any
    failure budget, never loses its verdict and verifies the device's own
    energy;
  * SECURE: forged, replayed and substituted pages, a truncated-tag search,
    a forged SESSION_CTL flood and a device clock out of policy never
    verify, and end in "verification denied" or "clock out of policy".
"""

import os
import random
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_rig as rig  # noqa: E402
import ant_provenance_verifier as ver  # noqa: E402

S = rig.S


def active(r):
    live = [s for s in r.dv.sessions if s.keys is not None]
    return live[-1]


def ride(seconds=600, close=True, seed=1, loss=None, **kw):
    r = rig.Rig(seed=seed, loss=loss or rig.Loss(seed=seed), **kw)
    r.open()
    r.run(seconds)
    s = active(r)
    if close:
        r.close(s)
        r.run(90)
    return r, s


def close_at(r):
    """The close's acceptance instant: SessionLayer's `closed` log event."""
    return [e[0] for e in r.hooks.log if e[1] == "closed"][-1]


def device_failures(r, slot):
    """F_dev charges on the device: SessionLayer's `failed` log events
    ([slot, sub-op, candidate counter, failures so far])."""
    return sum(1 for e in r.hooks.log if e[1] == "failed" and
               e[2][0] == slot)


def is_t_change(page):
    return page[0] == pv.PAGE_SESSION and page[1] & 0x80 and \
        (page[1] >> 4) & 3 == pv.NOTICE_T_CHANGE


def is_state(page):
    return page[0] == pv.PAGE_SESSION and page[1] & 0x80 and \
        (page[1] >> 4) & 3 == pv.NOTICE_STATE


def ctl_sub_op(frame):
    if frame[0] == pv.PAGE_TRANSFER and frame[2] >> 4 == pv.OP_SESSION_CTL:
        return (frame[3] >> 5) & 3
    return None


def log_events(s, what):
    return [e for e in s.log if e[1] == what]


class Honest(unittest.TestCase):
    def assert_honest(self, r, s, closed=True):
        why = (s.verdicts, s.f_used)
        self.assertEqual(s.f_used, 0, why)
        self.assertEqual(r.charged(), 0, why)
        self.assertFalse(s.denied, why)
        self.assertFalse(s.clock_fault, why)
        for cp in s.checkpoints:
            lt = r.device.latched[cp.tick]
            self.assertEqual(cp.accumulator, lt.energy)
            self.assertEqual(cp.epoch, lt.epoch)
        if closed:
            self.assertIsNotNone(s.close, why)
            self.assertIsNotNone(s.final, why)
            # 12.1.8 "Close": E at acceptance from the updates processed
            # so far; the update in progress falls after the close.
            at = close_at(r)
            m = s.close.statement.manifest
            self.assertEqual(s.final["accumulator"], m.accumulator)
            upper = r.device.energy_at(at)
            lower = r.device.energy_at(at - r.period)
            self.assertTrue(lower <= m.accumulator <= upper,
                            (lower, m.accumulator, upper))
            self.assertEqual(s.ride_total(), (
                m.accumulator - s.opening.manifest.accumulator) % (1 << 32))


class TestLossSweeps(Honest):
    """Every request, object and control frame is exposed to the same loss
    (pages, request frames and their ACKs), so these also drop each kind
    of frame and ACK in turn."""

    def test_scattered_5_to_8_percent_every_T(self):
        for carriage, codes in (("0x0B", (0, 1, 3)), ("fec", (1, 3))):
            for p in (0.05, 0.08):
                for code in codes:
                    with self.subTest(carriage=carriage, p=p, t_code=code):
                        seed = int(p * 100) * 10 + code
                        r, s = ride(900, seed=seed, t_code=code,
                                    carriage=carriage,
                                    loss=rig.Loss(seed=seed, scattered=p))
                        self.assert_honest(r, s)
                        self.assertGreater(len(s.checkpoints), 0)

    def test_clustered_at_channel_crossings(self):
        """ADR 0024: every 204.6 s a 3 s window at 60 % loss holding a run
        of eight frames lost in a row, over 6 % scattered loss."""
        for code in (0, 3):
            with self.subTest(t_code=code):
                r, s = ride(1500, seed=40 + code, t_code=code,
                            loss=rig.Loss(seed=40 + code, scattered=0.06,
                                          crossings=True))
                self.assert_honest(r, s)

    def test_clustered_on_a_sprint_end_and_a_coast(self):
        def power(t):
            if 300 <= t < 315:
                return 1100                     # sprint
            if 400 <= t < 430:
                return 0                        # coast
            return 240

        for code in (0, 3):
            with self.subTest(t_code=code):
                loss = rig.Loss(seed=7 + code, scattered=0.06,
                                clusters=((313, 5, 0.7), (405, 10, 0.6)))
                r, s = ride(700, seed=7, t_code=code, power=power,
                            loss=loss)
                self.assert_honest(r, s)

    def test_a_genuine_page_is_never_charged_over_random_schedules(self):
        rng = random.Random(2026)
        for i in range(16):
            code = rng.choice((0, 1, 2, 3))
            carriage = rng.choice(("0x0B", "fec"))
            base = rng.randrange(100, 400)
            spikes = {rng.randrange(60, 500) for _ in range(4)}

            def power(t, base=base, spikes=spikes):
                return 2600 if int(t) in spikes else base

            loss = rig.Loss(seed=i, scattered=rng.uniform(0.05, 0.08),
                            crossings=rng.random() < 0.5,
                            clusters=((rng.randrange(60, 500),
                                       rng.uniform(1, 6), 0.6),))
            with self.subTest(i=i, t_code=code, carriage=carriage):
                r, s = ride(600, seed=100 + i, t_code=code,
                            carriage=carriage, power=power, loss=loss,
                            device_ppm=rng.randrange(-100, 101))
                self.assert_honest(r, s)

    def test_honest_ride_gate_twenty_ride_hours(self):
        """Twenty one-hour rides across T, carriage, loss model and clock
        error: the fraction losing eligibility (any charge or any verdict
        but "closed") is reported and must be zero."""
        lost = []
        for i in range(20):
            code = (0, 1, 2, 3)[i % 4]
            carriage = "fec" if i % 5 == 4 else "0x0B"
            loss = rig.Loss(seed=500 + i, scattered=0.05 + 0.03 * (i % 4) / 3,
                            crossings=i % 2 == 0,
                            clusters=((1200 + 37 * i, 8, 0.6),))
            r, s = ride(3600, seed=500 + i, t_code=code, carriage=carriage,
                        loss=loss, device_ppm=(i % 7 - 3) * 30,
                        power=lambda t, i=i: 150 + (i * 13 + int(t) // 60)
                        % 250)
            ok = s.f_used == 0 and [v[1] for v in s.verdicts] == \
                [ver.VERDICT_CLOSED]
            if not ok:
                lost.append((i, s.verdicts, s.f_used))
        self.assertEqual(lost, [], "%d of 20 rides lost eligibility"
                         % len(lost))


class TestOpeningAndBuffering(Honest):
    def test_70_s_opening_at_T_2_s_start_notice_places_the_first(self):
        """Under commands the opening statement takes about 70 s; the start
        notice places the first checkpoint: no re-anchor, nothing charged."""
        r, s = ride(400, seed=11, t_code=0,
                    prov_every=lambda t: 10 if t < 90 else 4,
                    loss=rig.Loss(seed=11, scattered=0.06))
        opened = log_events(s, "opened")[0][0]
        self.assertGreater(opened - s.open_send, 60 * ver.US)
        self.assertEqual(log_events(s, "re-anchor"), [])
        self.assert_honest(r, s)
        self.assertTrue(s.start_verified)

    def test_every_start_notice_dropped_one_re_anchor_no_loop(self):
        r = rig.Rig(seed=11, t_code=0,
                    prov_every=lambda t: 10 if t < 90 else 4,
                    loss=rig.Loss(seed=11, scattered=0.06))
        r.tamper = lambda p, a: None if is_t_change(p) else p
        r.open()
        r.run(400)
        s = active(r)
        self.assertEqual(len(log_events(s, "re-anchor")), 1)
        self.assertLessEqual(len(log_events(s, "tighten")), 1)
        self.assertFalse(s.start_verified)
        statement = log_events(s, "statement")[0][0]
        self.assertTrue(any(c.arrival < statement for c in s.checkpoints),
                        "buffered pages were replayed")
        self.assert_honest(r, s, closed=False)

    def test_an_opening_statement_that_needs_a_resend(self):
        dropped = []

        def drop_first_frame_5(page, at):
            if page[0] == pv.PAGE_TRANSFER and page[1] >> 6 == \
                    pv.KIND_STATEMENT and page[1] & 0x1F == 5 and not dropped:
                dropped.append(at)
                return None
            return page

        r = rig.Rig(seed=12, t_code=0, loss=rig.Loss(seed=12, scattered=0.0))
        r.tamper = drop_first_frame_5
        r.open()
        r.run(240)
        s = active(r)
        self.assertTrue(dropped)
        buffered = [o for _, o in r.outcomes if o.result == ver.BUFFERED]
        self.assertTrue(buffered)
        self.assertTrue(s.start_verified)
        self.assertGreater(len(s.checkpoints), 50)
        self.assert_honest(r, s, closed=False)

    def test_checkpoints_queued_behind_a_35_s_stall_at_T_2_s_verify(self):
        r, s = ride(300, seed=13, t_code=0,
                    loss=rig.Loss(seed=13, scattered=0.06),
                    relay=rig.Relay(holds=((120, 155),)))
        burst = [o for a, o in r.outcomes if o.kind == "checkpoint" and
                 abs(a / S - 155.02) < 0.3]
        self.assertGreater(len(burst), 5)
        self.assertTrue(all(o.result == ver.VERIFIED for o in burst))
        self.assert_honest(r, s)

    def test_a_relay_delaying_35_s_each_way_at_T_2_s_no_loop(self):
        """The mapping is as wide as the index span: one tighten, then
        "resolution not met"; no re-anchor loop and no charge."""
        r = rig.Rig(seed=14, t_code=0, loss=rig.Loss(seed=14),
                    relay=rig.Relay(up_s=35, down_s=35))
        r.open()
        r.run(900)
        s = active(r)
        self.assertLessEqual(len(log_events(s, "re-anchor")), 1)
        self.assertEqual(len(log_events(s, "tighten")), 1)
        # V8, L5: per interval, never a session verdict.
        self.assertTrue(s.unresolved)
        self.assertNotIn(ver.VERDICT_RESOLUTION, [v[1] for v in s.verdicts])
        self.assertEqual(s.f_used, 0)
        self.assertFalse(s.clock_fault)

    def test_a_dropout_long_enough_for_two_wraps_re_anchors_and_recovers(
            self):
        r, s = ride(700, seed=15, t_code=3, power=lambda t: 1600,
                    loss=rig.Loss(seed=15, scattered=0.05,
                                  clusters=((200, 100, 1.0),)))
        reasons = [e[2] for e in log_events(s, "re-anchor")]
        self.assertIn("the gap could hold two wraps", reasons)
        after = [c for c in s.checkpoints if c.arrival >
                 log_events(s, "statement")[0][0]]
        self.assertGreater(len(after), 10)
        self.assert_honest(r, s)


class TestNoticesAndT(Honest):
    def test_two_epoch_changes_between_checkpoints_notices_dropped(self):
        """Verifies on the second epoch candidate, never re-anchors; the
        epoch seen without its notice asks for a statement."""
        r = rig.Rig(seed=16, t_code=3, loss=rig.Loss(seed=16))
        r.tamper = lambda p, a: None if is_state(p) else p
        r.open()
        r.at_time(201, lambda: r.device.change(r.at, left_gain=10100))
        r.at_time(204, lambda: r.device.change(r.at, left_gain=10200))
        r.run(400)
        s = active(r)
        r.close(s)
        r.run(90)
        second = [o for _, o in r.outcomes if o.kind == "checkpoint" and
                  o.result == ver.VERIFIED and len(o.tried) >= 2 and
                  o.tried[-1][2] == o.tried[0][2] + 2]
        self.assertTrue(second)
        self.assertEqual(log_events(s, "re-anchor"), [])
        self.assertTrue(log_events(s, "epoch without a notice"))
        self.assert_honest(r, s)

    def test_four_settings_changes_inside_one_gap_with_notices(self):
        r = rig.Rig(seed=17, t_code=3, loss=rig.Loss(seed=17,
                                                     scattered=0.06))
        r.open()
        for k, t in enumerate((201, 203, 205.5, 207.7)):
            r.at_time(t, lambda k=k: r.device.change(
                r.at, left_gain=10010 + k))
        r.run(400)
        s = active(r)
        r.close(s)
        r.run(90)
        self.assertEqual(log_events(s, "re-anchor"), [])
        self.assertGreaterEqual(s.checkpoints[-1].epoch, 4)
        self.assert_honest(r, s)

    def test_set_T_with_every_notice_dropped(self):
        """Confirmed by a checkpoint under the new T (event 2)."""
        r = rig.Rig(seed=18, t_code=3, loss=rig.Loss(seed=18,
                                                     scattered=0.06))
        r.open()
        r.run(150)
        s = active(r)
        r.tamper = lambda p, a: None if is_t_change(p) else p
        sent = r.control(s, pv.SUBOP_SET_T, 1)
        r.run(200)
        self.assertIsNone(s.pending_t)
        self.assertEqual(s.confirmed_wo_notice, sent.counter)
        self.assertTrue([c for c in s.checkpoints if c.t_code == 1])
        r.close(s)
        r.run(90)
        self.assert_honest(r, s)

    def test_set_T_never_delivered_unconfirmed_until_event_3(self):
        r = rig.Rig(seed=19, t_code=3, loss=rig.Loss(seed=19,
                                                     scattered=0.06),
                    keepalive_s=900)
        r.open()
        r.run(150)
        s = active(r)
        r.uplink_tamper = lambda f, a: [] if ctl_sub_op(f) == \
            pv.SUBOP_SET_T else [f]
        sent = r.control(s, pv.SUBOP_SET_T, 1)
        before = len(s.checkpoints)
        r.run(60)
        self.assertGreater(len(s.checkpoints), before + 1)  # old-T pages
        self.assertEqual(s.pending_t, (sent.counter, 1))   # prove nothing
        r.keepalive(s)
        r.run(120)
        cleared = log_events(s, "set T unconfirmed cleared (event 3)")
        self.assertTrue(cleared)
        later = [c for c, t in s.echo_time.items() if c > sent.counter]
        self.assertTrue(later)
        self.assertEqual(s.t_at(s.b), 3)
        self.assert_honest(r, s, closed=False)

    def test_a_close_while_a_set_T_is_pending(self):
        """R80: the close cancels only grants not yet in effect; the verifier
        keeps the unconfirmed set T as a candidate and the ride closes
        clean."""
        r = rig.Rig(seed=20, t_code=3, loss=rig.Loss(seed=20))
        r.uplink_tamper = lambda f, a: [] if ctl_sub_op(f) == \
            pv.SUBOP_SET_T else [f]
        r.open()
        r.run(150)
        s = active(r)
        r.control(s, pv.SUBOP_SET_T, 0)
        r.close(s)
        r.run(90)
        self.assertEqual(s.pending_t[1], 0)
        self.assert_honest(r, s)

    def test_eight_keepalives_lost_in_a_row(self):
        """The server never runs more than six counters ahead, repeats only
        its newest frame, and the control channel recovers."""
        r = rig.Rig(seed=21, t_code=3, loss=rig.Loss(seed=21))
        r.open()
        r.run(120)
        s = active(r)
        lost = []

        def drop(frame, at):
            if ctl_sub_op(frame) == pv.SUBOP_KEEPALIVE and len(lost) < 8:
                lost.append(frame)
                return []
            return [frame]

        r.uplink_tamper = drop
        ahead = []
        for k in range(12):
            r.at_time(121 + 4 * k, lambda: r.keepalive(s))
        for k in range(200):
            r.at_time(121 + k * 0.5, lambda: ahead.append(
                s.next_counter - 1 - s.confirmed))
        r.run(200)
        self.assertEqual(len(lost), 8)
        self.assertLessEqual(max(ahead), 6)
        self.assertGreater(s.confirmed, 6)
        self.assertEqual(device_failures(r, s.slot), 0)
        self.assert_honest(r, s, closed=False)

    def test_a_lost_ack_repeats_and_the_stored_echo_comes_back(self):
        r = rig.Rig(seed=22, t_code=3, loss=rig.Loss(seed=22))
        r.open()
        r.run(100)
        s = active(r)
        r.uplink_tamper = lambda f, a: [f, f] if ctl_sub_op(f) == \
            pv.SUBOP_KEEPALIVE else [f]
        r.keepalive(s)
        r.run(30)
        self.assertTrue([o for _, o in r.outcomes if o.kind == "echo" and
                         o.result == ver.DUPLICATE])
        self.assert_honest(r, s, closed=False)


class TestFixRound1(Honest):
    def test_R75_grant_verified_then_a_70_s_dropout(self):
        """T 16 s to 2 s granted and announced, then 70 s out: the old T is
        outside its schedule and the new T past its span; the verifier
        re-anchors instead of stalling, and charges nothing."""
        r = rig.Rig(seed=60, t_code=3, loss=rig.Loss(seed=60,
                                                     scattered=0.05))
        r.open()
        r.run(150)
        s = active(r)
        # The grant's notices get through; every checkpoint from the set T
        # on is lost for 70 s, so b stays before the grant's effective tick.
        r.tamper = lambda p, a: None if (
            p[0] == pv.PAGE_SESSION and not p[1] & 0x80 and
            150 * S <= a < 220 * S) else p
        sent = r.control(s, pv.SUBOP_SET_T, 0)
        r.run(400)
        self.assertGreaterEqual(s.confirmed, sent.counter)
        self.assertEqual(s.t_at(s.b), 0)
        self.assertTrue(log_events(s, "re-anchor"))
        late = [c for c in s.checkpoints if c.arrival > s.checkpoints[0]
                .arrival + 200 * ver.US and c.t_code == 0]
        self.assertGreater(len(late), 50)
        r.close(s)
        r.run(90)
        self.assert_honest(r, s)

    def test_R75_grant_notices_lost_in_the_dropout(self):
        r = rig.Rig(seed=61, t_code=3, loss=rig.Loss(
            seed=61, scattered=0.05, clusters=((152, 72, 1.0),)))
        r.open()
        r.run(150)
        s = active(r)
        r.control(s, pv.SUBOP_SET_T, 0)
        r.run(400)
        self.assertIsNone(s.pending_t)
        self.assertGreater(len([c for c in s.checkpoints
                                if c.t_code == 0]), 50)
        r.close(s)
        r.run(90)
        self.assert_honest(r, s)

    def test_L3_a_final_page_after_the_close_object_is_judged(self):
        held = []

        def hold_finals(page, at):
            if page[0] == pv.PAGE_SESSION and page[1] & 0x80 and \
                    (page[1] >> 4) & 3 == pv.NOTICE_FINAL:
                held.append(page)
                return None
            return page

        r = rig.Rig(seed=62, t_code=3, loss=rig.Loss(seed=62))
        r.open()
        r.run(150)
        s = active(r)
        r.tamper = hold_finals
        r.released.add(s)            # the server holds its release back
        r.close(s)
        r.run(120)
        self.assertIsNotNone(s.close)
        self.assertIsNone(s.final)
        self.assertTrue(held)
        r.tamper = None
        for k, page in enumerate(held):
            r.downlink.append((r.at + k, page))
        r.run(5)
        self.assertIsNotNone(s.final)
        self.assertEqual(s.verdict(), ver.VERDICT_CLOSED)
        self.assertEqual(s.state, "ended")   # echo and final both verified
        self.assert_honest(r, s)

    def test_R79_close_checks(self):
        """A validly signed close that breaks R79 is refused: accumulator
        below the last checkpoint, dev_norm range excluding the manifests',
        statement counter not above the session's latest."""
        import gen_provenance_vectors as g1
        r = rig.Rig(seed=63, t_code=3, loss=rig.Loss(seed=63))
        r.open()
        r.run(200)
        s = active(r)
        r.close(s)
        r.run(90)
        st = s.close.statement
        cert, serving = s.cert, s.serving

        def resign(manifest=None, tail=None):
            m = manifest or st.manifest
            t = tail or st.tail
            tbs = pv.tbs_close(cert.hash(), serving, s.open_hash, m, t)
            return pv.CloseStatement(m, t, pv.sign(g1.vector_key("device"),
                                                   tbs))

        import dataclasses
        low = resign(dataclasses.replace(
            st.manifest, accumulator=s.checkpoints[-1].accumulator - 1))
        self.assertIn("close accumulator below the last checkpoint",
                      s.close_problems_of(low, None))
        dn = resign(tail=dataclasses.replace(st.tail, dev_norm_low=10,
                                             dev_norm_high=12))
        self.assertTrue([p for p in s.close_problems_of(dn, None)
                         if p.startswith("close dev_norm range excludes")])
        ctr = resign(dataclasses.replace(
            st.manifest, statement_counter=s.statement_counter))
        self.assertIn("close statement counter",
                      s.close_problems_of(ctr, None))
        self.assertEqual(s.close_problems_of(st, None), [])

    def test_R74_a_reopen_after_R_is_exhausted_verifies_nothing(self):
        pol = ver.VerifierPolicy(F=16, R=6)
        r = rig.Rig(seed=64, t_code=3, loss=rig.Loss(seed=64), policy=pol)
        r.open()
        r.run(100)
        s1 = active(r)
        TestAttacks().flood(r, 101, 600, every=1.0, seed=9)
        while not s1.denied:
            r.run(1)
        r.schedule = []
        self.assertEqual(r.budget.used, 6)
        r.open()
        r.run(200)
        s2 = r.dv.sessions[-1]
        self.assertTrue(s2.denied)
        self.assertEqual(s2.checkpoints, [])
        self.assertEqual(s2.f_used, 0)
        self.assertEqual(r.budget.used, 6)

    def test_round2_a_closed_session_never_captures_its_slot(self):
        """Close, release, reopen in slot 0: the new session verifies
        checkpoints and R is unchanged; junk pages after the close never
        move the closed session's verdict."""
        r = rig.Rig(seed=70, t_code=3, loss=rig.Loss(seed=70,
                                                     scattered=0.05))
        r.open()
        r.run(150)
        s1 = active(r)
        r.close(s1)
        r.run(90)
        self.assertEqual(s1.verdict(), ver.VERDICT_CLOSED)
        self.assertEqual(s1.state, "ended")
        rng = random.Random(3)
        for k in range(40):
            junk = bytes([pv.PAGE_SESSION, rng.choice((0x00, 0xA0, 0xB0))
                          | rng.randrange(16)]) + \
                bytes(rng.randrange(256) for _ in range(6))
            r.downlink.append((r.at + k, junk))
        r.run(5)
        self.assertEqual(s1.verdict(), ver.VERDICT_CLOSED)
        r.open()
        r.run(300)
        s2 = active(r)
        self.assertIsNot(s1, s2)
        self.assertEqual(s2.slot, s1.slot)
        self.assertGreater(len(s2.checkpoints), 10)
        self.assertEqual(r.budget.used, 0)
        self.assertEqual(s1.verdict(), ver.VERDICT_CLOSED)

    def test_round2_R78_calibration_during_an_opening_needing_resend(self):
        """R78 keyed on t_A (c5d8ae09): over-air calibrations while the
        opening statement needs a RESEND charge nothing."""
        dropped = []

        def drop_frame_5(page, at):
            if page[0] == pv.PAGE_TRANSFER and page[1] >> 6 == \
                    pv.KIND_STATEMENT and page[1] & 0x1F == 5 and \
                    not dropped:
                dropped.append(at)
                return None
            return page

        r = rig.Rig(seed=71, t_code=3, loss=rig.Loss(seed=71),
                    calibration_limit_s=10)
        r.tamper = drop_frame_5
        r.open()
        for k in range(12):
            r.at_time(3 + 5 * k, lambda: r.device.calibrate(r.at, 2,
                                                            over_air=True))
        r.run(400)
        s = active(r)
        self.assertTrue(dropped)
        self.assertGreater(r.device.state.epoch, 2)
        self.assertEqual(s.f_used, 0)
        self.assertGreater(len(s.checkpoints), 15)

    def test_round2_L7_a_denied_session_can_still_be_released(self):
        r = rig.Rig(seed=72, t_code=3, loss=rig.Loss(seed=72))
        r.open()
        r.run(100)
        s = active(r)
        TestAttacks().flood(r, 101, 600, every=1.0, seed=4)
        while not s.denied:
            r.run(1)
        r.schedule = []
        r.close(s)
        r.run(120)
        self.assertTrue(s.close_signed)
        self.assertIsNone(s.close)
        self.assertEqual(s.verdict(), ver.VERDICT_DENIED)
        self.assertIsNotNone(s.release_counter)
        self.assertTrue([e for e in r.hooks.log if e[1] == "released"])

    def test_R76_R77_over_air_calibration_attack(self):
        """A nearby radio sends calibration requests at 1 Hz for 10 min.
        With R77 (10 s limit, in the rig's device wrapper) and R76
        (SessionLayer coalesces state notices) the epoch bumps at most once
        per 10 s and no honest page is charged."""
        r = rig.Rig(seed=50, t_code=3, loss=rig.Loss(seed=50,
                                                     scattered=0.08),
                    calibration_limit_s=10)
        r.open()
        for k in range(600):
            r.at_time(120 + k, lambda: r.device.calibrate(r.at, 2,
                                                          over_air=True))
        r.run(800)
        s = active(r)
        self.assertGreater(r.device.refused_calibrations, 500)
        self.assertLessEqual(r.device.state.epoch, 61)
        self.assertEqual(s.f_used, 0)
        self.assertFalse(s.denied)
        self.assertGreater(len(s.checkpoints), 40)


def is_kind(page, kind):
    return page[0] == pv.PAGE_SESSION and bool(page[1] & 0x80) and \
        (page[1] >> 4) & 3 == kind


class TestFixRound3(Honest):
    """Package 4bv3: rulings R84, R85 and R86 on the rig."""

    def test_R85_junk_after_a_withheld_release_never_denies(self):
        """Reviewer probe r2_a: the close verified with its echo and final
        page lost and the server slow to release. Junk pages that the
        closed session must judge (its close counter's echo, or any final
        page) cost one charge at most, then nothing: the verdict stays
        "closed", the finish is "resolution not met"."""
        for lost in ("echo+final", "final"):
            with self.subTest(lost=lost):
                r = rig.Rig(seed=33, t_code=3, loss=rig.Loss(seed=33))
                closing = []

                def tamper(p, a, lost=lost):
                    if closing and (is_kind(p, pv.NOTICE_FINAL) or (
                            lost == "echo+final" and
                            is_kind(p, pv.NOTICE_ECHO))):
                        return None
                    return p
                r.tamper = tamper
                r.open()
                r.run(300)
                s = active(r)
                closing.append(True)
                r.released.add(s)            # the release is withheld
                r.close(s)
                r.run(60)
                self.assertEqual(s.state, "closed")
                self.assertEqual(s.verdict(), ver.VERDICT_CLOSED)
                self.assertEqual(s.finish(), "pending")
                rng = random.Random(7)
                for n in range(200):
                    if lost == "echo+final":
                        v = ((s.close_counter % 8) << 17) | \
                            rng.randrange(1 << 17)
                        kind = pv.NOTICE_ECHO
                    else:
                        v, kind = rng.randrange(1 << 20), pv.NOTICE_FINAL
                    page = pv.NoticePage(s.slot, kind, v, bytes(
                        rng.randrange(256) for _ in range(4))).encode()
                    r.dv.on_page(page, r.server_us())
                self.assertEqual(s.state, "ended")
                self.assertEqual(s.f_used, 1)
                self.assertEqual(r.budget.used, 1)
                self.assertEqual(s.verdict(), ver.VERDICT_CLOSED)
                self.assertEqual(s.finish(), ver.VERDICT_RESOLUTION)
                self.assertIsNotNone(s.ride_total())

    def test_R84_a_cleanly_closed_session_survives_a_later_R_exhaustion(
            self):
        """Reviewer probe r2_a (B): R exhausted later in the race by a
        forged flood on a second session. The first session, closed
        cleanly before, keeps "closed" and its ride total; the session
        open at the exhaustion and a later reopen are denied (R74)."""
        pol = ver.VerifierPolicy(F=16, R=20)
        r = rig.Rig(seed=36, t_code=3, loss=rig.Loss(seed=36), policy=pol)
        r.open()
        r.run(300)
        s1 = active(r)
        r.close(s1)
        r.run(90)
        self.assert_honest(r, s1)
        total = s1.ride_total()
        rng = random.Random(7)
        victims = []
        while not r.budget.exhausted:
            r.open()
            r.run(100)
            s = active(r)
            self.assertIsNot(s, s1)
            victims.append(s)
            while not s.denied:
                r.run(17)
                r.dv.on_page(TestAttacks().forge(s, rng, r.server_us()),
                             r.server_us())
            if not r.budget.exhausted:
                r.close(s)
                r.run(90)
        self.assertEqual(r.budget.used, pol.R)
        self.assertEqual(s1.verdict(), ver.VERDICT_CLOSED)
        self.assertFalse(s1.denied)
        self.assertEqual(s1.summary(r.server_us())["verdict"],
                         ver.VERDICT_CLOSED)
        self.assertEqual(s1.finish(), "verified")
        self.assertEqual(s1.ride_total(), total)
        self.assertEqual(victims[-1].verdict(), ver.VERDICT_DENIED)
        r.open()
        r.run(100)
        later = r.dv.sessions[-1]
        self.assertEqual(later.verdict(), ver.VERDICT_DENIED)
        self.assertEqual(later.checkpoints, [])

    def late_final_ride(self, settle_s):
        """A ride whose final page reaches the server 6 s after the close
        object verified: the relay holds every copy (the first send and the
        answers to repeated closes) until then, then delivers the first."""
        held = []
        until = []

        def hold_finals(page, at):
            if is_kind(page, pv.NOTICE_FINAL) and                     (not until or at < until[0]):
                held.append(page)
                return None
            return page

        r = rig.Rig(seed=62, t_code=3, loss=rig.Loss(seed=62),
                    release_settle_s=settle_s)
        r.open()
        r.run(150)
        s = active(r)
        r.tamper = hold_finals
        r.close(s)
        while s not in r.close_seen:
            r.run(0.5)
        self.assertTrue(held)
        self.assertIsNone(s.final)
        late = r.close_seen[s] + 6 * S
        until.append(late)
        r.injected.append((late, held[0]))
        r.run(30)
        return r, s, late

    def test_R86_the_release_waits_for_a_late_final_page(self):
        """R86: the release follows the close's echo and final page, or
        10 s after the close verified. A final page arriving 6 s after the
        close is judged and gives the finish (the close's energy) its
        bound; the release is sent after it."""
        r, s, late = self.late_final_ride(10)
        self.assertIsNotNone(s.final)
        self.assertEqual(s.finish(), "verified")
        self.assertGreaterEqual(s.final["arrival"], r.server_us(late))
        release = [e for e in r.events if e[0] == "control" and
                   e[4] == s.release_counter]
        self.assertEqual(len(release), 1)
        self.assertGreaterEqual(release[0][1], s.final["arrival"])
        self.assertLess(release[0][1], r.server_us(late + 10 * S))
        self.assertEqual(s.verdict(), ver.VERDICT_CLOSED)
        self.assert_honest(r, s)
        # Before R86 (release at once) the same page arrives after the
        # release and the finish is never resolved.
        r, s, late = self.late_final_ride(0)
        self.assertIsNone(s.final)
        self.assertEqual(s.finish(), ver.VERDICT_RESOLUTION)
        self.assertEqual(s.verdict(), ver.VERDICT_CLOSED)

    def test_R86_a_lost_final_is_pulled_by_a_repeated_close(self):
        """The final page is lost on its first send (every copy that
        arrives before the close object verified). While the release waits,
        the rig repeats the close; the device answers the duplicate from its
        stored echo and final page (R68), the final verifies within the
        10 s and the release follows it."""
        dropped = []

        def drop_first_final(page, at):
            if is_kind(page, pv.NOTICE_FINAL) and s not in r.close_seen:
                dropped.append(page)
                return None
            return page

        r = rig.Rig(seed=62, t_code=3, loss=rig.Loss(seed=62))
        r.open()
        r.run(150)
        s = active(r)
        r.tamper = drop_first_final
        r.close(s)
        while s not in r.close_seen:
            r.run(0.5)
        self.assertTrue(dropped)
        self.assertIsNone(s.final)
        seen = r.server_us(r.close_seen[s])
        r.run(30)
        self.assertIsNotNone(s.final)
        self.assertLess(s.final["arrival"], seen + 10 * ver.US)
        # The device answered a duplicate of the close (R68).
        self.assertTrue([e for e in r.hooks.log if e[1] == "duplicate" and
                         r.server_us(e[0]) > seen])
        self.assertEqual(s.finish(), "verified")
        release = [e for e in r.events if e[0] == "control" and
                   e[4] == s.release_counter]
        self.assertEqual(len(release), 1)
        self.assertGreaterEqual(release[0][1], s.final["arrival"])
        self.assertLess(release[0][1], seen + 10 * ver.US)
        self.assert_honest(r, s)

    def test_R86_the_release_goes_10_s_after_the_close_without_a_final(
            self):
        r = rig.Rig(seed=62, t_code=3, loss=rig.Loss(seed=62))
        r.open()
        r.run(150)
        s = active(r)
        r.tamper = lambda p, a: None if is_kind(p, pv.NOTICE_FINAL) else p
        r.close(s)
        r.run(60)
        self.assertIsNone(s.final)
        self.assertIsNotNone(s.release_counter)
        release = [e for e in r.events if e[0] == "control" and
                   e[4] == s.release_counter][0][1]
        seen = r.server_us(r.close_seen[s])
        self.assertGreaterEqual(release, seen + 10 * ver.US)
        self.assertLess(release, seen + 11 * ver.US)
        self.assertEqual(s.finish(), ver.VERDICT_RESOLUTION)
        self.assertTrue([e for e in r.hooks.log if e[1] == "released"])


class TestAttacks(unittest.TestCase):
    def forge(self, s, rng, now=None):
        """A forged checkpoint the generator must evaluate: the index bits
        of the latest grid tick the mapping allows now (else the next one
        after b), a plausible accumulator, a random tag."""
        code = s.t_at(s.b)
        latest = None if now is None else s.latest_tick(now)
        if latest is not None and latest > s.b:
            idx = (latest >> code) & 31
        else:
            idx = ((s.b >> code) + 1) & 31
        return bytes([pv.PAGE_SESSION, (s.slot << 6) | ((s.e_b & 1) << 5)
                      | idx, rng.randrange(256), rng.randrange(256)]) + \
            bytes(rng.randrange(256) for _ in range(4))

    def flood(self, r, start, count, every=2.0, seed=1):
        rng = random.Random(seed)
        for k in range(count):
            def go():
                s = active(r)
                r.downlink.append((r.at, self.forge(s, rng,
                                                    r.server_us())))
            r.at_time(start + every * k, go)

    def assert_truthful(self, r, s):
        for cp in s.checkpoints:
            self.assertEqual(cp.accumulator,
                             r.device.latched[cp.tick].energy)

    def test_forged_page_flood_is_denied_never_verified(self):
        r = rig.Rig(seed=30, t_code=3, loss=rig.Loss(seed=30,
                                                     scattered=0.06))
        r.open()
        self.flood(r, 120, 600, every=1.0)
        r.run(800)
        s = active(r)
        self.assertTrue(s.denied)
        self.assertEqual(s.f_used, s.p.F)
        failed = [o for _, o in r.outcomes if o.result == ver.FAILED]
        self.assertEqual(len(failed), s.p.F)
        self.assertTrue(all(o.evaluations <= 8 for o in failed))
        self.assert_truthful(r, s)

    def test_a_truncated_tag_search_spends_at_most_F_x_C(self):
        """One page body tried with sequential tags: each wholly failed try
        is charged once, so the search ends after F pages and at most
        F x 8 MAC evaluations."""
        r = rig.Rig(seed=31, t_code=3, loss=rig.Loss(seed=31))
        r.open()
        r.run(120)
        s = active(r)
        tries = iter(range(1 << 20))

        def go():
            body = self.forge(s, random.Random(5), r.server_us())[:4]
            r.downlink.append((r.at, body + next(tries).to_bytes(4,
                                                                 "little")))
        for k in range(1500):
            r.at_time(121 + 0.5 * k, go)
        r.run(800)
        evals = sum(o.evaluations for _, o in r.outcomes
                    if o.kind == "checkpoint" and o.result == ver.FAILED)
        self.assertTrue(s.denied)
        self.assertLessEqual(evals, s.p.F * 8)
        self.assert_truthful(r, s)

    def test_pages_of_a_closed_session_replayed_into_the_next(self):
        r = rig.Rig(seed=32, t_code=3, loss=rig.Loss(seed=32))
        r.open()
        r.run(300)
        s1 = active(r)
        old = [p for _, p in r.sent_pages if p and p[0] == pv.PAGE_SESSION]
        r.close(s1)
        r.run(90)
        self.assertIsNotNone(s1.close)
        r.open()
        r.run(200)
        s2 = active(r)
        self.assertIsNot(s1, s2)
        before = set(s2.seen_verified)
        for k, p in enumerate(old):
            r.downlink.append((r.at + k, p))
        r.run(60)
        self.assertFalse(set(old) & (s2.seen_verified - before))
        self.assert_truthful(r, s2)

    def test_a_replayed_verified_page_is_a_duplicate(self):
        r = rig.Rig(seed=33, t_code=0, loss=rig.Loss(seed=33))
        r.open()
        r.run(150)
        s = active(r)
        page = next(p for p in s.seen_verified if p[1] & 0x80 == 0)
        r.downlink.append((r.at + 70 * S, page))      # an index wrap later
        r.run(80)
        self.assertEqual(s.f_used, 0)
        self.assertNotIn(page, s.seen_failed)

    def test_cross_slot_substitution_fails(self):
        r = rig.Rig(seed=34, t_code=3, loss=rig.Loss(seed=34))
        r.open()
        r.run(100)
        r.open()
        r.run(100)
        a, b = [s for s in r.dv.sessions if s.keys is not None][:2]
        self.assertNotEqual(a.slot, b.slot)
        flipped = []

        def swap(page, at):
            if page[0] == pv.PAGE_SESSION and not page[1] & 0x80 and \
                    len(flipped) < 3 and (page[1] >> 6) & 1 == a.slot:
                flipped.append(page)
                return bytes([page[0], page[1] ^ 0x40]) + page[2:]
            return page

        r.tamper = swap
        r.run(120)
        self.assertEqual(len(flipped), 3)
        self.assertEqual(b.f_used, 3)
        self.assertEqual(r.budget.used, 3)
        self.assert_truthful(r, a)
        self.assert_truthful(r, b)

    def test_a_falsely_repaired_page_costs_one_failure(self):
        r = rig.Rig(seed=35, t_code=3, loss=rig.Loss(seed=35))
        hit = []

        def flip(page, at):
            if page[0] == pv.PAGE_SESSION and not page[1] & 0x80 and \
                    at > 200 * S and not hit:
                hit.append(page)
                return page[:2] + bytes([page[2] ^ 1]) + page[3:]
            return page

        r.tamper = flip
        r.open()
        r.run(400)
        s = active(r)
        self.assertEqual(s.f_used, 1)
        self.assertFalse(s.denied)
        self.assert_truthful(r, s)

    def test_R_holds_across_reopens(self):
        pol = ver.VerifierPolicy(F=16, R=20)
        r = rig.Rig(seed=36, t_code=3, loss=rig.Loss(seed=36), policy=pol)
        r.open()
        r.run(100)
        s1 = active(r)
        self.flood(r, 101, 600, every=1.0, seed=2)
        while s1.f_used < 12:
            r.run(1)
        r.schedule = []
        self.assertFalse(s1.denied)
        r.close(s1)
        r.run(90)
        r.open()
        r.run(100)
        s2 = active(r)
        self.assertIsNot(s1, s2)
        self.flood(r, r.t_s() + 1, 600, every=1.0, seed=3)
        r.run(700)
        self.assertTrue(s2.denied)
        self.assertEqual(r.budget.used, 20)
        self.assertEqual(s2.f_used, 20 - s1.f_used)
        self.assertLess(s2.f_used, pol.F)

    def test_forged_session_ctl_flood_ends_at_F_dev_denied(self):
        """Forged keepalives at 4 Hz: the device ends the slot at F_dev with
        a terminal notice, which the verifier turns into "verification
        denied"; genuine frames sent before the cap still verify."""
        r = rig.Rig(seed=37, t_code=3, loss=rig.Loss(seed=37))
        r.open()
        r.run(120)
        s = active(r)
        rng = random.Random(4)
        for k in range(80):
            ctl = pv.SessionCtl(s.slot, 0, 0, rng.randrange(8),
                                bytes(rng.randrange(256) for _ in range(4)))
            frame = pv.split_request(pv.OP_SESSION_CTL, k % 16,
                                     ctl.payload())[0]
            r.uplink_injected.append((r.at + k * 8192, frame))
        echoes = s.verified_echoes
        r.at_time(r.t_s() + 3, lambda: r.keepalive(s))
        r.run(60)
        self.assertGreater(s.verified_echoes, echoes)
        self.assertTrue(s.denied)
        self.assertIn("F_dev", [v[2] for v in s.verdicts
                                if v[1] == ver.VERDICT_DENIED][0])

    def test_a_slow_device_clock_is_clock_out_of_policy(self):
        r = rig.Rig(seed=38, t_code=3, device_ppm=-3000,
                    loss=rig.Loss(seed=38, scattered=0.06))
        r.open()
        r.run(1200)
        s = active(r)
        self.assertTrue(s.clock_fault)
        self.assertFalse(s.denied)
        self.assert_truthful(r, s)

    def test_a_fast_device_clock_never_verifies_ahead_of_the_mapping(self):
        """V10: a clock running fast past the drift bound cannot empty the
        interval (nothing past D_hi can verify); its pages stop verifying
        and its echoes fail, ending in "verification denied". It is never
        verified with wrong placement."""
        r = rig.Rig(seed=39, t_code=3, device_ppm=3000,
                    loss=rig.Loss(seed=39, scattered=0.06))
        r.open()
        r.run(3600)
        s = active(r)
        self.assert_truthful(r, s)
        for cp in s.checkpoints:
            d_hi = s.mapping.d_hi(cp.arrival)
            self.assertLessEqual(cp.tick * 128, d_hi + s.mapping.widen(0))
        self.assertTrue(s.denied or s.state == "ended")

    def test_honest_clock_error_inside_the_bound_is_no_fault(self):
        for ppm in (-150, 150):
            with self.subTest(ppm=ppm):
                r = rig.Rig(seed=40, t_code=3, device_ppm=ppm,
                            loss=rig.Loss(seed=40, scattered=0.06))
                r.open()
                r.run(3600)
                s = active(r)
                self.assertFalse(s.clock_fault)
                self.assertEqual(s.f_used, 0)


if __name__ == "__main__":
    unittest.main()
