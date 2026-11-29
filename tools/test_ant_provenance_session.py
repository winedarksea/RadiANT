#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests for tools/ant_provenance_session.py (provenance package 4b-device).

    python -m unittest tools.test_ant_provenance_session   (from the repo root)

Each test asserts a rule of docs/radiant-security.md section 12 (12.1.7 to
12.1.11, 12.3.6, 12.3.7, 12.3.10) with expected values worked out from the
text: ticks, counters, energies and device times are computed here from the
rig's timeline (200 W updates every FE-C period from boot), and the expected
pages are built with the codec from those hand values, never read back from
the session layer.
"""

from __future__ import annotations

import json
import os
import random
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_model as model  # noqa: E402
import ant_provenance_session as ps  # noqa: E402

S = model.SECOND
TICK = model.TICK
FEC = model.FEC_PERIOD           # 8192 counts, 0.25 s
P = 200                          # W: E(B(n)) = 400 n J
T0 = 10 * S                      # every rig opens its first session here
KA, CLOSE, SET_T = pv.SUBOP_KEEPALIVE, pv.SUBOP_CLOSE, pv.SUBOP_SET_T
ZERO_TAG = b"\x00\x00\x00\x00"


def client(i=0, t_code=3, ctx=None) -> ps.VerifierClient:
    return ps.VerifierClient(ps.session_key("verifier-%d" % i), t_code,
                             ctx or bytes([0xA0 + i] * 15))


def dtime(at: int) -> int:
    """device_time = C64 mod 2^32, C64 at 64 Hz (12.1.8)."""
    return (at // 512) % (1 << 32)


def first_tick(open_at_step: int, c: int, frames: int = 26) -> int:
    """12.3.6 and the start notice: the opening statement's 26 frames go one
    per offered slot after the open; the start notice names the first
    boundary of T code c not latched when that pass ends (updates latch
    every boundary as it passes, rule 1)."""
    end = open_at_step + frames * FEC
    n_next = end // TICK + 1
    step = 1 << c
    return -(-n_next // step) * step


class Rig:
    """One device with the session layer, driven on a 0.25 s grid: each
    step is a measurement update of P W over the period, then one
    provenance slot offered (as on 0x0B with every slot free)."""

    def __init__(self, sp=None, *, params=None, state=None, power=P):
        self.b = ps.SessionBench(session_params=sp or ps.SessionParams(),
                                 params=params, state=state)
        self.dev = self.b.device
        self.layer = self.b.layer
        self.tr = self.dev.transport
        self.t = 0
        self.power = power
        self.pages = []

    def step(self, n=1, *, update=True, offer=True, ok=True):
        for _ in range(n):
            self.t += FEC
            if update:
                self.dev.update(self.t, self.power, FEC)
            if offer:
                page = self.b.offer(self.t, ok)
                if page is not None:
                    self.pages.append((self.t, page))

    def run_to(self, t_end, **kw):
        while self.t + FEC <= t_end:
            self.step(**kw)

    def rx(self, frame, dt=100) -> int:
        at = self.t + dt
        self.b.rx(at, frame)
        return at

    def open(self, c: ps.VerifierClient, tid=1, dt=100) -> int:
        at = self.t + dt
        self.b.rx_all(at, c.open_frames(tid))
        return at

    def connect(self, c: ps.VerifierClient, tid=1) -> int:
        """Open at the current step and offer slots until the opening
        statement's first pass ends; returns the slot."""
        self.open(c, tid)
        for _ in range(60):
            self.step()
            s = self.b._opened_for(c)
            if s is not None and s.state == ps.OPEN:
                c.accept_opening(s.statement, self.b.identity)
                return c.slot
        raise AssertionError("open did not complete")

    def session(self, slot) -> ps.Session:
        return self.layer.slots[slot]

    def sent(self, since=0) -> list:
        return [p for _, p in self.pages[since:]]

    def mark(self) -> int:
        return len(self.pages)

    def events(self, name) -> list:
        return [e for e in self.layer.log if e[1] == name]


def status(code, op, tid, detail=0) -> bytes:
    return pv.StatusFrame(code, (op << 4) | tid, detail).encode()


class OpenAndAdmission(unittest.TestCase):
    """12.1.10 admission, 12.1.6 / 12.1.7 the opening statement and keys,
    12.3.6 the start notice."""

    def test_open_signed_keys_agree_and_start_notice_names_first_checkpoint(
            self):
        r, c = Rig(), client(0, t_code=3)
        r.run_to(T0)
        r.connect(c)
        s = r.session(0)
        self.assertEqual((c.slot, c.granted), (0, 3))
        self.assertEqual(s.keys, c.keys)                 # 12.1.7 both ends
        self.assertEqual(c.statement.manifest.tick, T0 // TICK)   # rule 3
        first = first_tick(T0, 3)
        self.assertEqual(first, 16)
        start = c.page(pv.TChangeInput(0, first, 3, 0, 0, 0))
        r.step(8)
        self.assertEqual(r.sent().count(start), 4)       # notice repeats 4
        # No checkpoint before the start notice; the first one at tick 16
        # carries E(B(16)) = 200 W x 32 s.
        r.run_to(17 * TICK)
        ck = c.page(pv.CheckpointInput(0, 16, 3, 6400, 0))
        pages = r.sent()
        self.assertIn(ck, pages)
        self.assertLess(pages.index(start), pages.index(ck))
        ckpts = [p for p in pages if p[0] == 0xF5 and not p[1] & 0x80]
        self.assertEqual(ckpts, [ck])

    def test_granted_t_is_max_of_requested_and_floor(self):
        for sp, asked, granted in ((ps.SessionParams.fec(), 0, 1),
                                   (ps.SessionParams.fec(), 2, 2),
                                   (ps.SessionParams.power(), 0, 0),
                                   (ps.SessionParams.power(), 3, 3)):
            r, c = Rig(sp), client(0, asked)
            r.run_to(T0)
            r.connect(c)
            self.assertEqual(c.granted, granted, (sp, asked))

    def test_second_open_raised_to_the_code_that_fits(self):
        """0x0B budget 9/16: a session at code 0 loads 8/16, so a second
        open asking code 0 is raised through 1 (12/16) and 2 (10/16) to 3
        (9/16)."""
        r, a, b = Rig(ps.SessionParams.power()), client(0, 0), client(1, 0)
        r.run_to(T0)
        r.connect(a)
        r.run_to(T0 + 40 * S)
        r.connect(b, tid=2)
        self.assertEqual((b.slot, b.granted), (1, 3))

    def test_slots_full_when_code_3_does_not_fit(self):
        """FE-C budget 4/16: a session at the 4 s floor fills it; a second
        open at code 3 would make 5/16."""
        r, a, b = Rig(ps.SessionParams.fec()), client(0, 1), client(1, 3)
        r.run_to(T0)
        r.connect(a)
        r.run_to(T0 + 40 * S)
        m = r.mark()
        r.open(b, tid=2)
        r.step(4)
        self.assertIn(status(pv.STATUS_SLOTS_FULL, 4, 2), r.sent(m))
        self.assertIsNone(r.session(1))
        self.assertEqual(r.events("opened")[-1][2][0], 0)

    def test_slots_full_with_one_session_slot(self):
        r = Rig(ps.SessionParams(sessions=1))
        a, b = client(0), client(1)
        r.run_to(T0)
        r.connect(a)
        r.run_to(T0 + 40 * S)
        m = r.mark()
        r.open(b, tid=2)
        r.step(4)
        self.assertIn(status(pv.STATUS_SLOTS_FULL, 4, 2), r.sent(m))

    def test_admission_is_a_query(self):
        """SLOTS_FULL changes nothing, and an open refused by the open window
        after admission leaves the slot free (12.3.10 refusal order)."""
        r, a, b = Rig(), client(0), client(1)
        r.run_to(T0)
        r.connect(a)
        m = r.mark()
        at = r.open(b, tid=2)                # 6.5 s after a's open
        r.step(6)                            # after the start notice
        wait = -(-(327780 + 30 * S - at) // S)       # open window, 24 s
        self.assertEqual(wait, 24)
        self.assertIn(status(pv.STATUS_RATE_LIMITED, 4, 2, wait),
                      r.sent(m))
        self.assertIsNone(r.session(1))
        self.assertIsNone(r.tr.opens[1])

    def test_admission_counts_a_granted_t_not_yet_in_effect(self):
        """(Q6) A at code 3 is granted code 0 effective at a later boundary;
        until then a new open is admitted against A's larger load (8/16),
        so B is raised to code 3 rather than given code 0 (1 + 8 = 9)."""
        r, a, b = Rig(ps.SessionParams.power()), client(0, 3), client(1, 0)
        r.run_to(T0)
        r.connect(a)
        r.run_to(40 * S)
        r.rx(a.control(SET_T, 1, 3, t_code=0))   # tick 20 -> eff 21
        self.assertEqual(r.session(0).pending.eff_tick, 21)
        r.open(b, tid=4, dt=200)
        r.step(30)
        self.assertEqual(r.b._opened_for(b).t_code, 3)


class SessionControl(unittest.TestCase):
    """12.1.10 counter rules 1 to 7 on the device, 12.3.10's keyless
    limits."""

    def setUp(self):
        self.r, self.c = Rig(), client(0)
        self.r.run_to(T0)
        self.r.connect(self.c)
        self.r.run_to(20 * S)

    def echo(self, n, at):
        return self.c.page(pv.EchoInput(0, n, dtime(at)))

    def test_keepalive_echoes_counter_and_acceptance_time(self):
        r, c = self.r, self.c
        at = r.rx(c.control(KA, 1, 5), dt=1234)
        r.step(8)
        self.assertEqual(r.sent().count(self.echo(1, at)), 3)
        self.assertEqual(r.session(0).n_last, 1)

    def test_t_code_is_in_the_mac_and_ignored_for_keepalive(self):
        r, c = self.r, self.c
        at = r.rx(c.control(KA, 1, 5, t_code=2))
        self.assertEqual(r.session(0).n_last, 1)
        good = c.control(KA, 2, 6, t_code=0)
        bent = bytearray(good)
        bent[3] |= 2 << 3                       # T code 2, tag for 0
        r.rx(bytes(bent), dt=200)
        self.assertEqual((r.session(0).n_last, r.session(0).fails), (1, 1))
        r.step(8)
        self.assertIn(self.echo(1, at), r.sent())

    def test_replayed_older_frame_fails_once_and_changes_nothing(self):
        r, c = self.r, self.c
        f1 = c.control(KA, 1, 1)
        r.rx(f1)
        r.rx(c.control(KA, 2, 2), dt=200)
        m = r.mark()
        r.rx(f1, dt=300)          # candidate 9 (bits 1), tag is for 1
        s = r.session(0)
        self.assertEqual((s.n_last, s.fails), (2, 1))
        r.step(8)
        echoes = [p for p in r.sent(m) if p[0] == 0xF5
                  and p[1] & 0xB0 == 0xA0]
        self.assertEqual(len(echoes), 6)            # 3 for 1, 3 for 2

    def test_duplicate_resends_stored_echo_once_per_4_s(self):
        """Rule 3 (a lost ACK): the repeat has no effect but re-sending the
        stored echo, unchanged, at most once per 4 s; it does not reset the
        idle timer."""
        r, c = self.r, self.c
        f = c.control(KA, 1, 5)
        at = r.rx(f)
        r.step(8)
        e = self.echo(1, at)
        self.assertEqual(r.sent().count(e), 3)
        r.step(8)
        r.rx(f)                                   # 4 s on: re-sent
        r.rx(f, dt=200)                           # suppressed
        r.step(8)
        r.rx(f)                                   # 2 s later: suppressed
        r.step(8)
        s = r.session(0)
        self.assertEqual((s.n_last, s.fails, s.last_accept), (1, 0, at))
        self.assertEqual(r.sent().count(e), 4)
        self.assertEqual(len(r.events("duplicate")), 1)

    def test_window_of_eight_and_same_bits_after_seven_lost(self):
        """Counters 2..8 lost: 9 carries the same low bits as the accepted
        1 but other content, so it is not a duplicate and is accepted as
        n_last + 8. Then 10..17 lost: 18 (bits 2) is evaluated as 10 and
        fails."""
        r, c = self.r, self.c
        r.rx(c.control(KA, 1, 1))
        at = r.rx(c.control(KA, 9, 2), dt=200)
        self.assertEqual(r.session(0).n_last, 9)
        r.rx(c.control(KA, 18, 3), dt=300)
        s = r.session(0)
        self.assertEqual((s.n_last, s.fails), (9, 1))
        r.step(8)
        self.assertIn(self.echo(9, at), r.sent())

    def test_spare_sub_op_is_dropped_before_the_mac(self):
        r, c = self.r, self.c
        good = c.control(KA, 1, 1)
        spare = bytearray(good)
        spare[3] = (spare[3] & 0x9F) | (3 << 5)
        m = r.mark()
        for i in range(10):
            r.rx(bytes(spare), dt=100 + i)
        s = r.session(0)
        self.assertEqual((s.n_last, s.fails, s.accepted_any), (0, 0, False))
        self.assertFalse(r.events("failed") or r.events("dropped"))
        r.rx(good, dt=200)
        self.assertEqual(r.session(0).n_last, 1)
        r.step(8)
        self.assertEqual(len([p for p in r.sent(m) if p[0] == 0xF5
                              and p[1] & 0xB0 == 0xA0]), 3)

    def test_frame_for_a_slot_with_no_session_is_dropped(self):
        r, c = self.r, self.c
        r.rx(c.control(CLOSE, 1, 1, slot=1))
        self.assertIsNone(r.session(1))
        s = r.session(0)
        self.assertEqual((s.n_last, s.fails), (0, 0))

    def test_tag_under_the_other_direction_key_fails(self):
        """12.1.7: the device-to-verifier key never makes a control frame."""
        r, c = self.r, self.c
        tag = pv.ant_tag(c.keys.k_d2v, pv.ControlInput(KA, 0, 0, 1))
        r.rx(c.control(KA, 1, 1, tag=tag))
        self.assertEqual(r.session(0).fails, 1)

    def test_forged_keepalives_are_limited_before_the_mac(self):
        """12.3.10: forged keepalives pass the keyless checks and use up the
        4 per second allowance; the excess never reaches a CMAC and never
        ends the session."""
        r, c = self.r, self.c
        for i in range(20):
            r.rx(c.control(KA, 1, i & 15, tag=ZERO_TAG), dt=100 + i)
        s = r.session(0)
        self.assertEqual(s.fails, 4)
        self.assertEqual(r.tr.keepalive_dropped[0], 16)
        self.assertEqual(s.state, ps.OPEN)

    def test_forged_flood_reaches_f_dev_and_ends_with_terminal_notice(self):
        """Rule 4: F_dev = 64. 63 failures leave the session working; the
        64th ends it with the terminal notice (end_reason 1, counter
        0xFFFFFFFF, T code, the last tick latched), sent 4 times; then the
        keys are gone and frames are dropped (rule 6)."""
        r, c = self.r, self.c
        forged = c.control(CLOSE, 1, 0, tag=ZERO_TAG)
        for _ in range(63):
            r.rx(forged)
            r.step(offer=False)
        self.assertEqual(r.session(0).fails, 63)
        r.rx(c.control(KA, 1, 1), dt=200)
        self.assertEqual(r.session(0).n_last, 1)
        last_tick = r.t // TICK
        r.rx(forged, dt=300)
        self.assertIsNone(r.session(0))
        term = c.page(pv.TChangeInput(0, last_tick, 3, 0, pv.END_F_DEV,
                                      pv.COUNTER_TERMINAL))
        r.step(12)
        self.assertEqual(r.sent().count(term), 4)
        n_events = len(r.layer.log)
        r.rx(c.control(KA, 2, 2), dt=200)       # rule 6: never reaches us
        self.assertEqual(len(r.layer.log), n_events)
        self.assertIsNone(r.session(0))


class TChange(unittest.TestCase):
    """12.1.10 deterministic T change, refusals, 12.1.9 the T-change
    notice."""

    def test_granted_change_takes_effect_at_first_boundary_of_new_t(self):
        """Code 1 -> 3 asked in tick 17: effective at tick 24; checkpoints
        at code 1 continue at 18, 20, 22, then code 3 at 24 and 32."""
        r, c = Rig(), client(0, 1)
        r.run_to(T0)
        r.connect(c)
        r.run_to(17 * TICK + FEC)
        m = r.mark()
        r.rx(c.control(SET_T, 1, 1, t_code=3))
        note = c.page(pv.TChangeInput(0, 24, 3, 0, 0, 1))
        r.run_to(33 * TICK)
        got = [p for p in r.sent(m) if p[0] == 0xF5 and not p[1] & 0x80]
        want = [c.page(pv.CheckpointInput(0, n, cc, 400 * n, 0))
                for n, cc in ((18, 1), (20, 1), (22, 1), (24, 3), (32, 3))]
        self.assertEqual(got, want)
        self.assertEqual(r.sent(m).count(note), 4)

    def test_set_t_below_floor_is_refused_with_current_code(self):
        """(Q2) FE-C floor code 1: code 0 is refused; granted_T_code = 1
        and the effective tick is the first boundary of code 1 after the
        request."""
        r, c = Rig(ps.SessionParams.fec()), client(0, 1)
        r.run_to(T0)
        r.connect(c)
        r.run_to(21 * TICK + FEC)
        m = r.mark()
        r.rx(c.control(SET_T, 1, 1, t_code=0))
        r.step(8)
        self.assertEqual(r.sent(m).count(
            c.page(pv.TChangeInput(0, 22, 1, 1, 0, 1))), 4)
        self.assertEqual(r.session(0).t_code, 1)
        self.assertIsNone(r.session(0).pending)

    def test_set_t_over_budget_is_refused(self):
        """0x0B: A at code 0 (8/16) and B at code 3 (1/16); B asking code 2
        would make 10/16 > 9/16."""
        r, a, b = Rig(ps.SessionParams.power()), client(0, 0), client(1, 3)
        r.run_to(T0)
        r.connect(a)
        r.run_to(T0 + 40 * S)
        r.connect(b, tid=2)
        r.run_to(37 * TICK + FEC)
        m = r.mark()
        r.rx(b.control(SET_T, 1, 1, t_code=2))
        r.step(16)
        self.assertEqual(r.sent(m).count(
            b.page(pv.TChangeInput(1, 40, 3, 1, 0, 1))), 4)

    def test_duplicate_set_t_resends_stored_notice(self):
        r, c = Rig(), client(0, 3)
        r.run_to(T0)
        r.connect(c)
        r.run_to(20 * TICK + FEC)
        f = c.control(SET_T, 1, 1, t_code=1)
        r.rx(f)
        note = c.page(pv.TChangeInput(0, 22, 1, 0, 0, 1))
        r.step(8)
        r.run_to(24 * TICK + FEC)       # past the effective tick
        r.rx(f)
        r.step(8)
        self.assertEqual(r.sent().count(note), 5)
        self.assertEqual(r.session(0).t_code, 1)

    def test_close_cancels_a_set_t_not_yet_in_effect(self):
        r, c = Rig(), client(0, 1)
        r.run_to(T0)
        r.connect(c)
        r.run_to(17 * TICK + FEC)
        r.rx(c.control(SET_T, 1, 1, t_code=3))        # eff 24
        r.rx(c.control(CLOSE, 2, 2), dt=200)
        s = r.session(0)
        self.assertEqual((s.state, s.pending), (ps.HELD, None))

    def test_second_grant_replaces_a_pending_one(self):
        """(Q5) The latest authenticated grant wins."""
        r, c = Rig(), client(0, 1)
        r.run_to(T0)
        r.connect(c)
        r.run_to(17 * TICK + FEC)
        r.rx(c.control(SET_T, 1, 1, t_code=3))        # eff 24
        r.rx(c.control(SET_T, 2, 2, t_code=2), dt=200)    # eff 20
        self.assertEqual(r.session(0).pending.t_code, 2)
        r.run_to(25 * TICK)
        ck = [e[2] for e in r.events("checkpoint") if e[2][1] >= 18]
        self.assertEqual([(t, cc) for _, t, cc, _, _ in ck],
                         [(18, 1), (20, 2), (24, 2)])


class Close(unittest.TestCase):
    """12.1.8 "Close", 12.1.10 rules 5 to 7, 12.1.11, 12.3.6."""

    def opened(self, sp=None, state=None):
        r, c = Rig(sp, state=state), client(0, 3)
        r.run_to(T0)
        r.connect(c)
        return r, c

    def check_close(self, r, c, obj: bytes) -> pv.CloseStatement:
        st = pv.CloseStatement.decode(obj)
        tbs = st.tbs(r.b.identity.cert_hash, r.b.identity.serving,
                     c.open_hash)
        self.assertTrue(pv.verify(r.b.identity.certificate.public_key, tbs,
                                  st.signature))
        return st

    def close_object(self, r, slot=0) -> bytes:
        x = r.tr.closes[slot]
        return pv.join_object(x.frames)[3]

    def test_close_echo_final_then_signed_close(self):
        """Accepted between updates: device time and E(X) at acceptance,
        from the updates processed so far (an update in progress falls
        after the close); echo and final page 3 times each, before the
        close object."""
        r, c = self.opened()
        r.run_to(30 * S)
        r.rx(c.control(KA, 1, 1))
        r.run_to(40 * S + 3 * FEC)
        m = r.mark()
        at = r.rx(c.control(CLOSE, 2, 2), dt=4321)
        e_close = P * r.t // S                       # 8,150 J
        self.assertEqual(e_close, 8150)
        echo = c.page(pv.EchoInput(0, 2, dtime(at)))
        final = c.page(pv.FinalInput(0, 2, dtime(at), e_close, 0))
        r.step(6 + 22)
        sent = r.sent(m)
        self.assertEqual(sent[:6], [echo, final] * 3)
        obj = self.close_object(r)
        self.assertEqual(sent[6:28], pv.split_object(
            pv.KIND_CLOSE, r.tr.closes[0].toggle, pv.STATEMENT_CLOSE, obj))
        st = self.check_close(r, c, obj)
        self.assertEqual(st.manifest.tick, at // TICK)
        self.assertEqual(st.manifest.accumulator, e_close)
        self.assertEqual(st.tail.close_device_time, dtime(at))
        self.assertEqual(st.tail.slot, 0)
        self.assertEqual((st.tail.dev_norm_low, st.tail.dev_norm_high,
                          st.tail.dev_norm_was_unavailable,
                          st.tail.vouch_since_open), (3, 3, 0, 0))
        self.assertFalse(st.negative)
        self.assertEqual(st.manifest.statement_counter,
                         c.statement.manifest.statement_counter + 1)

    def test_counters_open_lowest_close_highest(self):
        """12.1.5: a plain statement fetched mid-session by another radio
        takes the counter between the open's and the close's."""
        r, c = self.opened()
        r.run_to(40 * S)
        r.b.rx_all(r.t + 100, pv.split_request(
            pv.OP_GET_STATEMENT, 9, pv.get_statement_payload(bytes(16))))
        r.step(40)
        r.rx(c.control(CLOSE, 1, 1))
        st = pv.CloseStatement.decode(self.close_object(r))
        self.assertEqual((c.statement.manifest.statement_counter,
                          st.manifest.statement_counter), (1, 3))

    def test_negative_state_that_came_and_went_signs_negative_close(self):
        r, c = self.opened()
        r.run_to(30 * S)
        r.dev.change(r.t + 50, vouch=0x10)
        r.step(8)
        r.dev.change(r.t + 50, vouch=0)
        r.step(8)
        r.rx(c.control(CLOSE, 1, 1))
        st = self.check_close(r, c, self.close_object(r))
        self.assertEqual((st.manifest.vouch, st.tail.vouch_since_open),
                         (0, 0x10))
        self.assertTrue(st.negative)
        self.assertEqual(pv.close_label(st.manifest, 0x10),
                         pv.LABELS["label_close_neg"])

    def test_dev_norm_range_and_unavailable_flag(self):
        r, c = self.opened()
        for v in (5, -2, pv.DEV_NORM_UNAVAILABLE, 4):
            r.step(4)
            r.dev.dev_norm(r.t + 10, v)
        r.rx(c.control(CLOSE, 1, 1))
        st = self.check_close(r, c, self.close_object(r))
        self.assertEqual((st.tail.dev_norm_low, st.tail.dev_norm_high,
                          st.tail.dev_norm_was_unavailable), (-2, 5, 1))

    def test_close_manifest_carries_change_after_last_boundary(self):
        """12.1.11: a setting changed after the last boundary is in the
        close's manifest, first affected tick = tick + 1; the final page
        carries the new epoch."""
        r, c = self.opened()
        r.run_to(41 * S)                         # B(20) latched at 40 s
        r.dev.change(r.t + 100, left_gain=10100)
        at = r.rx(c.control(CLOSE, 1, 1), dt=200)
        st = self.check_close(r, c, self.close_object(r))
        rec = st.manifest.settings
        self.assertEqual((st.manifest.tick, rec.epoch,
                          rec.first_affected_tick, rec.left_gain),
                         (20, 1, 21, 10100))
        r.step(6)
        self.assertIn(c.page(pv.FinalInput(0, 1, dtime(at), P * r.t // S
                                           - P * FEC * 6 // S, 1)),
                      r.sent())

    def test_close_is_never_refused_and_pre_empts_a_transfer(self):
        """A certificate's first pass is running (SENDING): the close is
        accepted, its replies and object go first, then the certificate
        resumes from its next unsent frame."""
        r, c = self.opened()
        r.run_to(40 * S)
        r.rx(pv.split_request(pv.OP_GET_CERT, 3, bytes(5))[0])
        r.step(5)
        cert = r.tr.shared.frames
        self.assertEqual(r.sent()[-5:], cert[:5])
        r.rx(c.control(CLOSE, 1, 1))
        self.assertEqual(r.session(0).state, ps.HELD)
        m = r.mark()
        r.step(6 + 22 + 16)
        sent = r.sent(m)
        self.assertEqual(sent[6:28], r.tr.closes[0].frames)
        self.assertEqual(sent[28:44], cert[5:21])

    def test_duplicate_close_resends_echo_and_final_without_relatching(
            self):
        r, c = self.opened()
        r.run_to(40 * S)
        f = c.control(CLOSE, 1, 1)
        at = r.rx(f)
        echo = c.page(pv.EchoInput(0, 1, dtime(at)))
        r.step(40)
        latched = dict(r.dev.latched)
        r.rx(f)
        r.rx(f, dt=200)                          # within 4 s: suppressed
        self.assertEqual(r.dev.latched, latched)
        r.step(4)
        self.assertEqual(r.sent().count(echo), 4)
        self.assertEqual(len(self.close_object(r)), pv.CLOSE_OBJECT_LEN)

    def test_release_frees_the_slot_at_once(self):
        """Rule 7: a close frame at exactly the close's counter plus one
        releases the slot with no reply; the next open gets the slot."""
        r, c = self.opened(ps.SessionParams(sessions=1))
        r.run_to(40 * S)
        r.rx(c.control(CLOSE, 3, 1))
        r.step(30)
        m = r.mark()
        r.rx(c.control(CLOSE, 4, 2))
        self.assertIsNone(r.session(0))
        self.assertIsNone(r.tr.closes[0])
        r.step(4)
        self.assertEqual(r.sent(m), [])
        c2 = client(1)
        r.connect(c2, tid=5)
        self.assertEqual(c2.slot, 0)

    def test_held_slot_drops_keepalive_and_set_t_before_the_mac(self):
        """Rule 6: for a slot whose close is held only close frames are
        evaluated (the duplicate close and the release). A keepalive or a
        set T, even one correctly tagged under K_v2d at the release
        counter, and forged ones, are dropped before any MAC: no reply, no
        F_dev charge, no release. A close frame with other counter bits
        has no window and is dropped too (Q3). The genuine release still
        works afterwards."""
        r, c = self.opened(ps.SessionParams(f_dev=3))
        r.run_to(40 * S)
        r.rx(c.control(CLOSE, 3, 1))
        s = r.session(0)
        r.step(40)                                 # replies and close sent
        m = r.mark()
        r.rx(c.control(KA, 4, 2))
        r.rx(c.control(SET_T, 4, 3, t_code=1), dt=200)
        for i in range(5):                         # forged: still no charge
            r.rx(c.control(KA, 4, 4 + i, tag=ZERO_TAG), dt=300 + 2 * i)
            r.rx(c.control(SET_T, 4, 9 + i, tag=ZERO_TAG), dt=301 + 2 * i)
        r.rx(c.control(CLOSE, 5, 15), dt=500)
        self.assertEqual((s.fails, s.state, s.k_v2d is None),
                         (0, ps.HELD, False))
        self.assertEqual(len([e for e in r.events("dropped")
                              if e[2] == [0, "held"]]), 13)
        self.assertFalse(r.events("failed"))
        r.step(8)
        self.assertEqual(r.sent(m), [])
        r.rx(c.control(CLOSE, 4, 0))
        self.assertIsNone(r.session(0))

    def test_failed_releases_count_against_f_dev_then_keys_go(self):
        """Failures in the session and at release share one F_dev (3 here).
        At the cap the held close stays, the keys go, and the close
        expires after its 5 min hold."""
        r, c = self.opened(ps.SessionParams(f_dev=3))
        r.run_to(40 * S)
        r.rx(c.control(KA, 1, 1, tag=ZERO_TAG))
        r.rx(c.control(CLOSE, 3, 2), dt=200)
        r.rx(c.control(CLOSE, 4, 3, tag=ZERO_TAG), dt=300)
        s = r.session(0)
        self.assertEqual((s.fails, s.k_v2d is None), (2, False))
        r.rx(c.control(CLOSE, 4, 4, tag=b"\x00\x00\x00\x01"), dt=400)
        self.assertEqual((s.fails, s.k_v2d), (3, None))
        r.rx(c.control(CLOSE, 4, 5), dt=500)     # the genuine release
        self.assertIs(r.session(0), s)
        r.step(30)
        signed = r.tr.closes[0].created
        r.dev.advance(signed + 300 * S - 1)
        self.assertIs(r.session(0), s)
        r.dev.advance(signed + 300 * S)
        self.assertIsNone(r.session(0))
        self.assertEqual(r.events("close_expired"), [[signed + 300 * S,
                                                      "close_expired", [0]]])


class TwoSlots(unittest.TestCase):
    """Two concurrent sessions: independent keys and counters, two closes,
    SLOTS_FULL while both are held, release of one."""

    def setUp(self):
        self.r = Rig(ps.SessionParams.power())
        self.a, self.b = client(0, 3), client(1, 3)
        self.r.run_to(T0)
        self.r.connect(self.a)
        self.r.run_to(T0 + 40 * S)
        self.r.connect(self.b, tid=2)

    def test_independent_counters_keys_and_checkpoints(self):
        r, a, b = self.r, self.a, self.b
        self.assertEqual((a.slot, b.slot), (0, 1))
        self.assertNotEqual(a.keys.okm, b.keys.okm)
        r.rx(a.control(KA, 1, 3))
        r.rx(b.control(KA, 1, 4), dt=200)
        self.assertEqual((r.session(0).n_last, r.session(1).n_last), (1, 1))
        # A frame for slot 1 tagged under slot 0's key fails on slot 1 only.
        r.rx(a.control(KA, 2, 5, slot=1), dt=300)
        self.assertEqual((r.session(0).fails, r.session(1).fails), (0, 1))
        m = r.mark()
        r.run_to(r.t + 17 * S)
        n = (r.t // TICK) // 8 * 8
        for cl in (a, b):
            self.assertIn(cl.page(pv.CheckpointInput(cl.slot, n, 3, 400 * n,
                                                     0)), r.sent(m))

    def test_two_closes_queue_both_held_slots_full_release_one(self):
        r, a, b = self.r, self.a, self.b
        r.run_to(r.t + 10 * S)
        r.rx(a.control(CLOSE, 1, 3))
        r.rx(b.control(CLOSE, 1, 4), dt=200)
        m = r.mark()
        r.step(12 + 44)
        sent = r.sent(m)
        self.assertEqual(sent[12:34], r.tr.closes[0].frames)
        self.assertEqual(sent[34:56], r.tr.closes[1].frames)
        c3 = client(2)
        m = r.mark()
        r.open(c3, tid=6)
        r.step(4)
        self.assertIn(status(pv.STATUS_SLOTS_FULL, 4, 6), r.sent(m))
        r.rx(b.control(CLOSE, 2, 5))
        self.assertIsNone(r.session(1))
        self.assertEqual(r.session(0).state, ps.HELD)
        r.step(8)                     # the request-frame bucket refills
        r.connect(c3, tid=7)
        self.assertEqual(c3.slot, 1)


class Lifetime(unittest.TestCase):
    """12.1.10 session lifetime: 300 s idle, 8 h, the terminal notice and
    the slot it holds."""

    def test_idle_timeout_from_open_and_from_last_accepted_frame(self):
        r, c = Rig(), client(0)
        r.run_to(T0)
        r.connect(c)
        opened = r.events("opened")[0][0]
        r.run_to(opened + 200 * S)
        at = r.rx(c.control(KA, 1, 1))
        dup = c.control(KA, 1, 1)
        r.run_to(at + 150 * S)
        r.rx(dup)                                 # duplicate: no reset
        r.rx(c.control(KA, 2, 2, tag=ZERO_TAG), dt=200)   # failure: none
        r.run_to(at + 300 * S - 1)
        self.assertEqual(r.session(0).state, ps.OPEN)
        last = r.dev.last_latched.tick
        r.step()
        self.assertIsNone(r.session(0))
        self.assertEqual(r.events("terminal")[0][:2], [at + 300 * S,
                                                       "terminal"])
        r.step(8)
        self.assertEqual(r.sent().count(c.page(pv.TChangeInput(
            0, last, 3, 0, pv.END_IDLE, pv.COUNTER_TERMINAL))), 4)

    def test_lifetime_8_h_ends_a_kept_alive_session(self):
        r, c = Rig(), client(0)
        r.run_to(T0)
        r.connect(c)
        opened = r.events("opened")[0][0]
        last = r.dev.last_latched.tick           # no update from here on
        n = 1
        t = r.t
        while t + 250 * S < opened + 8 * 3600 * S:
            t += 250 * S
            r.b.rx(t, c.control(KA, n, n & 15))
            n += 1
        self.assertEqual(r.session(0).n_last, n - 1)
        r.dev.advance(opened + 8 * 3600 * S - 1)
        self.assertEqual(r.session(0).state, ps.OPEN)
        r.dev.advance(opened + 8 * 3600 * S)
        self.assertIsNone(r.session(0))
        q = [x.page for x in r.tr.queue if x.kind == "terminal"]
        self.assertEqual(q, [c.page(pv.TChangeInput(
            0, last, 3, 0, pv.END_LIFETIME, pv.COUNTER_TERMINAL))])

    def test_terminal_notice_holds_the_slot_until_its_last_copy(self):
        r = Rig(ps.SessionParams(sessions=1, idle=60 * S))
        a, b = client(0), client(1)
        r.run_to(T0)
        r.connect(a)
        opened = r.events("opened")[0][0]
        r.run_to(opened + 60 * S - 1)
        r.step(offer=False)                      # terminal at 60 s, unsent
        self.assertIsNone(r.session(0))
        m = r.mark()
        r.open(b, tid=2)
        r.step(6)
        self.assertIn(status(pv.STATUS_SLOTS_FULL, 4, 2), r.sent(m))
        self.assertFalse(r.tr.slot_busy(0))
        r.run_to(r.t + 3 * S)
        r.connect(b, tid=3)
        self.assertEqual(b.slot, 0)


class EpochAndLatch(unittest.TestCase):
    """12.1.8 epoch and latch as the session sees them: state notices,
    checkpoint epochs, latch rule 2 while a session exists."""

    def opened(self, t_code=3):
        r, c = Rig(), client(0, t_code)
        r.run_to(T0)
        r.connect(c)
        return r, c

    def test_state_notice_at_first_affected_tick_one_per_boundary(self):
        """Two changes inside tick 33: one bump (epoch 1, first affected
        tick 34), one state notice raised at B(34); the checkpoint at 40
        carries epoch 1, the one at 32 epoch 0."""
        r, c = self.opened()
        r.run_to(33 * TICK + FEC)
        m = r.mark()
        r.dev.change(r.t + 10, left_gain=10050)
        r.dev.change(r.t + 20, reported_kind=1)
        r.run_to(41 * TICK)
        notes = [e for e in r.events("state")]
        self.assertEqual([e[2] for e in notes], [[0, 1, 34]])
        self.assertEqual(notes[0][0], 34 * TICK)
        sent = r.sent(m)
        self.assertEqual(sent.count(c.page(pv.StateInput(0, 34, 1))), 4)
        self.assertIn(c.page(pv.CheckpointInput(0, 40, 3, 16000, 1)), sent)

    def test_non_bumping_dev_norm_sample_raises_no_notice(self):
        r, c = self.opened()
        r.run_to(30 * S)
        r.dev.dev_norm(r.t + 10, 7)        # |7 - 3| <= threshold 8
        r.run_to(50 * S)
        self.assertEqual(r.events("state"), [])
        r.dev.dev_norm(r.t + 10, 12)       # |12 - 3| > 8: epoch rule 5
        r.run_to(54 * S)
        self.assertEqual([e[2] for e in r.events("state")],
                         [[0, 1, 50 * S // TICK + 1]])

    def test_state_notice_during_the_opening_first_pass(self):
        """(Q8) A bump after the opening manifest is announced even while
        the opening statement is still being sent."""
        r, c = Rig(), client(0)
        r.run_to(T0)
        r.open(c)
        r.step(2)
        r.dev.change(r.t + 10, left_gain=10050)
        r.step(30)
        self.assertEqual([e[2] for e in r.events("state")],
                         [[0, 1, (T0 + 2 * FEC) // TICK + 1]])

    def test_coasting_device_latches_at_transmit_while_a_session_exists(
            self):
        """Latch rule 2: no update after 40 s; with a session the boundary
        B(24) is latched at the first transmit at or after B(24) + U and
        its checkpoint carries the coasted total, 16,000 J."""
        r, c = self.opened()
        r.run_to(40 * S)
        t = r.t
        while t < 50 * S:
            t += FEC
            r.dev.transmit(t)
            page = r.b.offer(t)
            if page is not None:
                r.pages.append((t, page))
        self.assertIn(c.page(pv.CheckpointInput(0, 24, 3, 8000, 0)),
                      r.sent())
        lt = r.dev.latched[24]
        self.assertEqual((lt.rule, lt.at), ("transmit", 24 * TICK + FEC))

    def test_no_session_no_transmit_latch(self):
        r = Rig()
        r.run_to(20 * S)
        nxt = r.dev.next_n
        r.dev.transmit(30 * S)
        self.assertEqual(r.dev.next_n, nxt)
        r.t = 30 * S
        # And a held close is not a session either.
        c = client(0)
        r.step()
        r.connect(c)
        r.rx(c.control(CLOSE, 1, 1))
        nxt = r.dev.next_n
        r.dev.transmit(r.t + 10 * S)
        self.assertEqual(r.dev.next_n, nxt)


class LossTolerance(unittest.TestCase):
    """Each control frame and each ACK dropped in turn (goal gate
    "tolerant of real loss"), and an honest server under seeded scattered
    and clustered loss never spends F_dev."""

    def outcome(self, sub_op, loss):
        r, c = Rig(), client(0, 3)
        r.run_to(T0)
        r.connect(c)
        r.run_to(30 * S)
        f = c.control(sub_op, 1, 4, t_code=1 if sub_op == SET_T else 0)
        if loss != "frame":
            r.rx(f)                      # the device takes it
        if loss != "none":
            r.step(20)                   # ACK or frame lost: server repeats
            r.rx(f)
        r.step(40)
        s = r.session(0)
        return (s.state, s.n_last, s.fails, s.t_code if s.pending is None
                else s.pending.t_code, s.close_counter,
                len(r.events("closed")), len(r.events("accepted")))

    def test_each_control_frame_and_ack_dropped_in_turn(self):
        for sub_op in (KA, SET_T, CLOSE):
            base = self.outcome(sub_op, "none")
            for loss in ("frame", "ack"):
                self.assertEqual(self.outcome(sub_op, loss), base,
                                 (sub_op, loss))

    def test_release_frame_and_ack_dropped(self):
        for loss in ("none", "frame", "ack"):
            r, c = Rig(), client(0)
            r.run_to(T0)
            r.connect(c)
            r.run_to(30 * S)
            r.rx(c.control(CLOSE, 1, 1))
            r.step(30)
            rel = c.control(CLOSE, 2, 2)
            if loss != "frame":
                r.rx(rel)
            if loss != "none":
                r.step(4)
                r.rx(rel)                # a repeat on a free slot: dropped
            self.assertIsNone(r.session(0), loss)
            self.assertEqual(len(r.events("released")), 1, loss)

    @staticmethod
    def loss_pattern(seed, n, kind):
        """True = lost. 'scattered': 7 % independent; 'clustered': runs
        of 4 to 12 consecutive losses (a channel crossing, ADR 0024) about
        every 205 s at 4 Hz, plus 2 % scattered."""
        rng = random.Random(seed)
        if kind == "scattered":
            return [rng.random() < 0.07 for _ in range(n)]
        out = [rng.random() < 0.02 for _ in range(n)]
        i = rng.randrange(400)
        while i < n:
            for j in range(i, min(n, i + rng.randint(4, 12))):
                out[j] = True
            i += 820
        return out

    def run_honest(self, seed, kind, minutes=20):
        """A server sending a keepalive every 2 s, never more than six
        counters ahead of the last one confirmed by an echo it verified
        (12.1.10 server rule), repeating the pending frame past that;
        control frames and provenance pages are lost by the pattern."""
        r, c = Rig(), client(0, 3)
        r.run_to(T0)
        r.connect(c)
        steps = minutes * 60 * 4
        lose_up = self.loss_pattern(seed, steps, kind)
        lose_down = self.loss_pattern(seed + 1, steps, kind)
        sent = {}                        # counter -> frame
        confirmed, nxt = 0, 1
        tid = 0
        for i in range(steps):
            r.t += FEC
            r.dev.update(r.t, P, FEC)
            page = r.b.offer(r.t)
            if page is not None and not lose_down[i] and page[0] == 0xF5 \
                    and page[1] & 0xB0 == 0xA0:
                bits = page[1] >> 1 & 7
                for n in sorted(sent, reverse=True)[:8]:
                    if n & 7 != bits:
                        continue
                    hi = r.t // 512
                    low = ((page[1] & 1) << 16) | page[2] | page[3] << 8
                    d = hi - ((hi - low) % (1 << 17))
                    if c.page(pv.EchoInput(0, n, d)) == page:
                        confirmed = max(confirmed, n)
                    break
            if i % 8 == 4:
                if nxt <= confirmed + 6:
                    n, nxt = nxt, nxt + 1
                else:
                    n = nxt - 1          # repeat the pending frame
                if n not in sent:
                    tid = (tid + 1) & 15
                    sent[n] = c.control(KA, n, tid)
                if not lose_up[i]:
                    r.b.rx(r.t + 100, sent[n])
        return r, c, confirmed, nxt

    def test_honest_server_under_loss_never_spends_f_dev(self):
        for seed, kind in ((11, "scattered"), (12, "scattered"),
                           (21, "clustered"), (22, "clustered")):
            r, c, confirmed, nxt = self.run_honest(seed, kind)
            s = r.session(0)
            self.assertEqual(s.fails, 0, (seed, kind))
            self.assertEqual(s.state, ps.OPEN, (seed, kind))
            self.assertGreater(confirmed, 500, (seed, kind))
            # The close, sent until echoed, is accepted on the first copy
            # the device hears, whatever was lost.
            f = c.control(CLOSE, nxt, 0)
            r.rx(f)
            self.assertEqual(r.session(0).state, ps.HELD)
            self.assertEqual(r.session(0).fails, 0)


class CrossCheckApi(unittest.TestCase):
    """The scripted-device API that 4b-verifier's cross-check drives."""

    SCRIPT = {
        "session_params": {"floor_t_code": 0, "budget16": 9},
        "verifiers": {"A": {"key": "verifier-3", "t_code": 2,
                            "context": "a3" * 15}},
        "ephemeral": ["device-ephemeral-5"],
        "events": (
            [{"at": i * FEC, "op": "update", "value": 150, "dt": FEC}
               for i in range(1, 41)]
            + [{"at": 40 * FEC + 100, "op": "open", "verifier": "A",
                "tid": 1}]
            + [{"at": 40 * FEC + 200, "op": "offers", "count": 40}]
            + [{"at": 80 * FEC + 300, "op": "ctl", "verifier": "A",
                "sub_op": 0, "counter": 1, "tid": 2}]
            + [{"at": 80 * FEC + 400, "op": "ctl", "verifier": "A",
                "sub_op": 1, "counter": 2, "tid": 3}]
            + [{"at": 80 * FEC + 500, "op": "offers", "count": 40}]),
    }

    def test_run_script_is_json_deterministic_and_matches_the_spec(self):
        out = ps.run_script(self.SCRIPT)
        self.assertEqual(json.loads(json.dumps(out)), out)
        self.assertEqual(ps.run_script(self.SCRIPT), out)
        a = out["sessions"]["A"]
        self.assertEqual((a["slot"], a["t_code"]), (0, 2))
        st = pv.OpeningStatement.decode(bytes.fromhex(a["opening"]))
        self.assertEqual(st.device_eph_pub, pv.compressed_of(
            ps.session_key("device-ephemeral-5")))
        k_d2v = bytes.fromhex(a["k_d2v"])
        # The keepalive at 80 x 8192 + 300 counts is echoed with its device
        # time; the close with E = 150 W x 40 updates x 0.25 s = 1500 J
        # (no update after the 40th).
        at_ka, at_close = 80 * FEC + 300, 80 * FEC + 400
        pages = [bytes.fromhex(p) for _, p in out["offers"] if p]
        echo = pv.session_page(k_d2v, pv.EchoInput(0, 1, at_ka // 512))
        final = pv.session_page(k_d2v, pv.FinalInput(0, 2, at_close // 512,
                                                     1500, 0))
        self.assertEqual(pages.count(echo), 3)
        self.assertEqual(pages.count(final), 3)
        events = [e[1] for e in out["log"]]
        self.assertEqual(events[:2], ["opened", "start"])
        self.assertIn("closed", events)

    def test_published_keys_are_registered(self):
        import ant_provenance_devkeys as devkeys
        self.assertIn("ant_provenance_session", devkeys.GENERATORS)
        table = devkeys.DEVELOPMENT_KEYS_HEX
        for key in ps.published_public_keys():
            self.assertIn(bytes(key).hex(), table)
        with self.assertRaises(ValueError):
            ps.session_key("unpublished")


if __name__ == "__main__":
    unittest.main()
