# SPDX-License-Identifier: Apache-2.0
"""Unit tests of the provenance verifier's session rules (package
4b-verifier): the candidate generator, budgets F and R, re-anchor and
buffering, notices, the time echo and final page, the time mapping and the
server's counter rules (docs/radiant-provenance-spec.md 12.1.10, 12.2.1 to
12.2.5). Each test builds a session at a stated state with
VerifierSession.restored, so it reads like a set 2 case."""

import ast
import os
import sys
import unittest
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_verifier as ver  # noqa: E402

REPO = Path(__file__).resolve().parent.parent
K = bytes(range(16))
KV = bytes(range(16, 32))
T0 = 10 ** 9                         # a server time, us
TICK_US = ver.US_PER_TICK


def session(**kw):
    base = dict(k_d2v=K, k_v2d=KV, slot=0, equipment=pv.CLASS_TRAINER,
                b=1000, t_a=1000, a_b=50_000, e_b=4, t_sched=[(0, 0)])
    base.update(kw)
    return ver.VerifierSession.restored(**base)


def ckpt(tick, code, acc, epoch, slot=0, key=K):
    return pv.checkpoint_page(key, pv.CheckpointInput(slot, tick, code,
                                                      acc % (1 << 32),
                                                      epoch))


def judge(s, page, latest_tick, arrival=T0):
    """Judge `page` arriving at `arrival` with D_hi such that L is
    `latest_tick` (the mapping's only bound)."""
    s.mapping = ver.TimeMapping(s.p.drift_ppm)
    s.set_d_hi(arrival, latest_tick * 128 + 64)
    return s.on_page(page, arrival)


class TestCandidateGenerator(unittest.TestCase):
    def test_first_checkpoint_at_the_start_notice_tick_first_try(self):
        """12.2.1: the start notice sets b = t0 - 2^c, so the announced
        tick is the first candidate, with the opening statement as the
        energy base; nothing is charged."""
        s = session(b=1000, t_a=1000, start_verified=False,
                    any_checkpoint=False, t_sched=[(0, 3)])
        start = pv.notice_page(K, pv.TChangeInput(0, 1016, 3, 0, 0, 0))
        out = judge(s, start, 1010)
        self.assertEqual(out[0].kind, "start")
        self.assertEqual(out[0].result, ver.VERIFIED)
        self.assertEqual(s.b, 1008)
        self.assertEqual(s.t_a, 1000)
        out = judge(s, ckpt(1016, 3, 50_000 + 4000, 4), 1017)
        self.assertEqual(out[0].result, ver.VERIFIED)
        self.assertEqual(out[0].evaluations, 1)
        self.assertEqual(out[0].tried[0], [3, 1016, 4, 54_000])
        self.assertEqual(s.f_used, 0)

    def test_the_start_notice_never_moves_b_backwards(self):
        s = session(b=1000, start_verified=False, any_checkpoint=False,
                    t_sched=[(0, 3)])
        judge(s, pv.notice_page(K, pv.TChangeInput(0, 1004, 3, 0, 0, 0)),
              1004)
        self.assertEqual(s.b, 1000)

    def test_near_the_index_limit(self):
        """n = 31 intervals still yields a candidate; n = 32 yields none,
        nothing is evaluated and the verifier re-anchors and buffers."""
        s = session(b=1000, t_a=1000)
        page = ckpt(1031, 0, 50_000 + 31 * 500, 4)
        out = judge(s, page, 1031)
        self.assertEqual(out[0].result, ver.VERIFIED)
        s = session(b=1000, t_a=1000)
        page = ckpt(1032, 0, 50_000 + 32 * 500, 4)
        out = judge(s, page, 1032)
        self.assertEqual(out[0].result, ver.BUFFERED)
        self.assertEqual(out[0].evaluations, 0)
        self.assertEqual(s.buffering, "reanchor")
        self.assertTrue(s.wants()["fetch"])
        self.assertEqual(s.f_used, 0)

    def test_a_tick_later_than_L_is_no_candidate(self):
        s = session(b=1000)
        out = judge(s, ckpt(1010, 0, 51_000, 4), 1009)
        self.assertEqual(out[0].result, ver.NO_CANDIDATE)
        self.assertEqual(s.f_used, 0)

    def test_across_an_epoch_change_second_epoch_candidate(self):
        """Two epoch changes between checkpoints: the received bit matches
        e_b + 2, the second candidate; it verifies and spends nothing."""
        s = session(e_b=4)
        out = judge(s, ckpt(1004, 0, 52_000, 6), 1004)
        self.assertEqual(out[0].result, ver.VERIFIED)
        self.assertEqual([t[2] for t in out[0].tried], [4, 6])
        self.assertEqual(s.e_b, 6)
        self.assertEqual(s.f_used, 0)

    def test_with_a_set_T_unconfirmed(self):
        """T outermost: c, then c'. A checkpoint under the new T verifies
        on the c' candidates and clears "unconfirmed" (event 2)."""
        s = session(b=1000, t_sched=[(0, 0)], pending_t=(5, 2),
                    sent=[(5, "set_t", T0)], next_counter=6)
        page = ckpt(1004, 2, 52_000, 4)
        out = judge(s, page, 1020)
        self.assertEqual(out[0].result, ver.VERIFIED)
        # T = 0 gives tick 1019 (two epochs, wrap admitted at 38 s), then
        # T = 2 gives 1004 (the wrap would be 8.4 kW: pruned).
        self.assertEqual([t[:2] for t in out[0].tried],
                         [[0, 1019]] * 4 + [[2, 1004]])
        self.assertIsNone(s.pending_t)
        self.assertEqual(s.confirmed_wo_notice, 5)
        self.assertEqual(s.t_at(1004), 2)

    def test_never_more_than_eight_in_the_pinned_order(self):
        """A page that fails everything with two T codes, two epochs and the
        wrap candidate admitted costs exactly 8 evaluations, in order."""
        s = session(b=1000, t_a=990, t_sched=[(0, 1)], pending_t=(3, 2),
                    sent=[(3, "set_t", T0)], next_counter=4)
        bad = bytearray(ckpt(1008, 2, 50_100, 4))
        bad[4] ^= 1
        out = judge(s, bytes(bad), 1016)
        o = out[0]
        self.assertEqual(o.result, ver.FAILED)
        self.assertEqual(o.evaluations, 8)
        self.assertTrue(o.charged)
        a1, a2 = 50_100, 50_100 + 65536
        self.assertEqual(o.tried, [
            [1, 1016, 4, a1], [1, 1016, 4, a2], [1, 1016, 6, a1],
            [1, 1016, 6, a2],
            [2, 1008, 4, a1], [2, 1008, 4, a2], [2, 1008, 6, a1],
            [2, 1008, 6, a2]])

    def test_zero_increase_verifies_first(self):
        s = session()
        out = judge(s, ckpt(1001, 0, 50_000, 4), 1001)
        self.assertEqual((out[0].result, out[0].evaluations),
                         (ver.VERIFIED, 1))

    def test_2400_W_over_2_s_verifies_first(self):
        s = session()
        out = judge(s, ckpt(1001, 0, 50_000 + 4800, 4), 1001)
        self.assertEqual((out[0].result, out[0].evaluations),
                         (ver.VERIFIED, 1))

    def test_64_s_gap_at_1100_W_verifies_on_the_wrap_candidate(self):
        s = session(t_sched=[(0, 0)])
        out = judge(s, ckpt(1032 - 0, 0, 50_000 + 1100 * 62, 4), 1031)
        # 62 s: still one wrap at 1100 W? 68,200 J > 65,536: wrap.
        self.assertEqual(out[0].result, ver.NO_CANDIDATE)  # 1032 > L
        s = session(t_sched=[(0, 1)], b=1000, t_a=1000)
        out = judge(s, ckpt(1032, 1, 50_000 + 1100 * 64, 4), 1032)
        self.assertEqual(out[0].result, ver.VERIFIED)
        self.assertEqual(out[0].evaluations, 2)
        self.assertEqual(out[0].tried[1][3], 50_000 + 70_400)
        self.assertEqual(s.f_used, 0)

    def test_the_bound_prunes_only_the_wrap_candidate(self):
        """A 4 s gap: A2 would mean 16 kW, so only A1 is tried per epoch."""
        s = session()
        bad = bytearray(ckpt(1002, 0, 51_000, 4))
        bad[5] ^= 1
        out = judge(s, bytes(bad), 1002)
        self.assertEqual(out[0].evaluations, 2)
        self.assertTrue(all(t[3] == 51_000 for t in out[0].tried))

    def test_two_wraps_reanchor_before_any_evaluation(self):
        """88 s at the 1,500 W bound reaches 131,072 J: re-anchor and
        buffer, nothing evaluated; at 86 s the page is evaluated."""
        s = session(t_sched=[(0, 1)], b=1000, t_a=1000)
        out = judge(s, ckpt(1044, 1, 60_000, 4), 1044)
        self.assertEqual(out[0].result, ver.BUFFERED)
        self.assertEqual(s.buffering, "reanchor")
        s = session(t_sched=[(0, 1)], b=1000, t_a=1000)
        out = judge(s, ckpt(1042, 1, 60_000, 4), 1042)
        self.assertEqual(out[0].result, ver.VERIFIED)

    def test_replay_one_index_wrap_later_fails(self):
        """The full tick is in the MAC: a genuine page for tick t judged
        when its index bits resolve to t + 32 x 2^c fails."""
        s = session(b=1010, t_a=1010, a_b=55_000)
        page = ckpt(1000, 0, 50_000, 4)
        out = judge(s, page, 1032)
        self.assertEqual(out[0].result, ver.FAILED)
        self.assertEqual(out[0].tried[0][1], 1032)

    def test_cross_slot_substitution_fails(self):
        s = session(slot=1)
        page = bytearray(ckpt(1001, 0, 50_100, 4, slot=0))
        page[1] |= 0x40                      # relabelled as slot 1
        out = judge(s, bytes(page), 1001)
        self.assertEqual(out[0].result, ver.FAILED)

    def test_a_state_notice_raises_the_epoch_base_from_its_tick(self):
        s = session(e_b=4, state_notices=[(5, 1003)])
        self.assertEqual(s.epoch_base_at(1002), 4)
        self.assertEqual(s.epoch_base_at(1003), 5)
        out = judge(s, ckpt(1004, 0, 51_000, 5), 1004)
        self.assertEqual((out[0].result, out[0].evaluations),
                         (ver.VERIFIED, 1))


class TestBudgets(unittest.TestCase):
    def forged(self, tick, n):
        page = bytearray(ckpt(tick, 0, 50_000, 4))
        page[4:8] = n.to_bytes(4, "little")
        return bytes(page)

    def test_duplicates_cost_nothing(self):
        s = session()
        good = ckpt(1001, 0, 50_500, 4)
        judge(s, good, 1001)
        out = judge(s, good, 1001)
        self.assertEqual(out[0].result, ver.DUPLICATE)
        bad = self.forged(1002, 7)
        judge(s, bad, 1002)
        self.assertEqual(s.f_used, 1)
        out = judge(s, bad, 1002)
        self.assertEqual(out[0].result, ver.DUPLICATE)
        self.assertEqual(s.f_used, 1)

    def test_two_wholly_failed_pages_re_anchor(self):
        s = session()
        judge(s, self.forged(1001, 1), 1001)
        self.assertIsNone(s.buffering)
        judge(s, self.forged(1001, 2), 1001)
        self.assertEqual(s.buffering, "reanchor")
        out = s.on_page(self.forged(1001, 3), T0)
        self.assertEqual(out[0].result, ver.BUFFERED)
        self.assertEqual(s.f_used, 2)

    def test_a_failed_page_is_not_re_evaluated_after_a_re_anchor(self):
        s = session()
        bad = self.forged(1001, 1)
        judge(s, bad, 1001)
        s.buffering = "reanchor"
        s.buffer = [(T0, bad)]
        out = s._end_buffering(T0)
        self.assertEqual(out[0].result, ver.DUPLICATE)
        self.assertEqual(s.f_used, 1)

    def test_F_exhausted_denies(self):
        s = session(policy=ver.VerifierPolicy(F=4))
        for i in range(4):
            s.buffering = None
            judge(s, self.forged(1001, 10 + i), 1001)
        self.assertTrue(s.denied)
        self.assertIn(ver.VERDICT_DENIED, [v[1] for v in s.verdicts])
        out = s.on_page(ckpt(1001, 0, 50_000, 4), T0)
        self.assertEqual(out[0].result, ver.IGNORED)

    def test_R_holds_across_reopens(self):
        pol = ver.VerifierPolicy(F=16, R=5)
        budget = ver.EntrantBudget(pol.R)
        a = session(policy=pol)
        a.budget = budget
        for i in range(3):
            a.buffering = None
            judge(a, self.forged(1001, 20 + i), 1001)
        self.assertFalse(a.denied)
        b = session(policy=pol)
        b.budget = budget
        for i in range(2):
            b.buffering = None
            judge(b, self.forged(1001, 30 + i), 1001)
        self.assertTrue(b.denied)
        self.assertEqual(budget.used, 5)

    def test_reserved_end_reason_costs_nothing(self):
        s = session()
        page = bytearray(pv.notice_page(K, pv.TChangeInput(
            0, 1001, 0, 0, 3, pv.COUNTER_TERMINAL)))
        page[1] |= 0x01                    # end_reason 3 -> 7
        out = judge(s, bytes(page), 1001)
        self.assertEqual(out[0].result, ver.NOT_EVALUATED)
        self.assertEqual(s.f_used, 0)


class TestNotices(unittest.TestCase):
    def test_state_notice_window_and_effect(self):
        """Epoch in [e_b - 32, e_b + 31]: a late copy of an older epoch
        resolves to itself; a verified notice asks for a statement."""
        s = session(e_b=40)
        out = judge(s, pv.notice_page(K, pv.StateInput(0, 990, 9)), 1000)
        self.assertEqual(out[0].result, ver.VERIFIED)
        self.assertEqual(out[0].detail["epoch"], 9)
        self.assertTrue(s.wants()["fetch"])
        s = session(e_b=40)
        out = judge(s, pv.notice_page(K, pv.StateInput(0, 1003, 71)), 1000)
        self.assertEqual(out[0].detail["epoch"], 71)

    def test_effective_tick_up_to_eight_ahead(self):
        s = session()
        out = judge(s, pv.notice_page(K, pv.StateInput(0, 1008, 5)), 1000)
        self.assertEqual(out[0].result, ver.VERIFIED)
        s = session(b=20000, t_a=20000)
        out = judge(s, pv.notice_page(K, pv.StateInput(0, 20009, 5)), 20000)
        self.assertEqual(out[0].result, ver.FAILED)  # resolves 20009 - 16384
        self.assertEqual(out[0].tried[0][0], 20009 - 16384)

    def test_flipped_field_or_wrong_type_fails(self):
        s = session()
        page = bytearray(pv.notice_page(K, pv.StateInput(0, 1001, 5)))
        page[2] ^= 1
        self.assertEqual(judge(s, bytes(page), 1001)[0].result, ver.FAILED)
        page = bytearray(pv.notice_page(K, pv.StateInput(0, 1001, 8)))
        page[1] = (page[1] & ~0x30) | 0x10   # as a T change
        s = session(start_verified=False)
        self.assertEqual(judge(s, bytes(page), 1001)[0].result, ver.FAILED)

    def test_t_change_counters_in_order(self):
        s = session(pending_t=(9, 1), confirmed_wo_notice=6,
                    start_verified=False, sent=[(9, "set_t", T0)],
                    next_counter=10)
        self.assertEqual(s.t_change_counters(), [9, 6, 0])

    def test_delayed_notice_and_start_notice_never_confirm_a_pending_set_T(
            self):
        s = session(pending_t=(9, 1), start_verified=False,
                    sent=[(4, "set_t", T0), (9, "set_t", T0)],
                    next_counter=10)
        old = pv.notice_page(K, pv.TChangeInput(0, 1004, 1, 0, 0, 4))
        out = judge(s, old, 1001)
        self.assertEqual(out[0].result, ver.FAILED)
        self.assertEqual(s.pending_t, (9, 1))
        start = pv.notice_page(K, pv.TChangeInput(0, 1004, 0, 0, 0, 0))
        out = judge(s, start, 1001)
        self.assertEqual(out[0].kind, "start")
        self.assertEqual(s.pending_t, (9, 1))

    def test_t_change_notice_reports_a_refusal(self):
        s = session(pending_t=(9, 0), t_sched=[(0, 2)],
                    sent=[(9, "set_t", T0)], next_counter=10)
        page = pv.notice_page(K, pv.TChangeInput(0, 1004, 2, 1, 0, 9))
        out = judge(s, page, 1001)
        self.assertEqual(out[0].result, ver.VERIFIED)
        self.assertEqual(out[0].detail["refused"], 1)
        self.assertIsNone(s.pending_t)
        self.assertEqual(s.t_at(1100), 2)
        self.assertEqual(s.confirmed, 9)

    def test_granted_t_change_schedules_the_new_T(self):
        s = session(pending_t=(9, 2), sent=[(9, "set_t", T0)],
                    next_counter=10)
        judge(s, pv.notice_page(K, pv.TChangeInput(0, 1004, 2, 0, 0, 9)),
              1001)
        self.assertEqual(s.t_at(1003), 0)
        self.assertEqual(s.t_at(1004), 2)
        # An old-T checkpoint before the change, then a new-T one at it.
        self.assertEqual(judge(s, ckpt(1002, 0, 50_800, 4), 1002)[0].result,
                         ver.VERIFIED)
        out = judge(s, ckpt(1004, 2, 51_600, 4), 1004)
        self.assertEqual(out[0].result, ver.VERIFIED)
        self.assertEqual(s.t_sched, [(1004, 2)])

    def test_terminal_notices(self):
        s = session()
        page = pv.notice_page(K, pv.TChangeInput(0, 1000, 0, 0, 1,
                                                 pv.COUNTER_TERMINAL))
        judge(s, page, 1001)
        self.assertTrue(s.denied)
        s = session()
        page = pv.notice_page(K, pv.TChangeInput(0, 1000, 0, 0, 2,
                                                 pv.COUNTER_TERMINAL))
        judge(s, page, 1001)
        self.assertFalse(s.denied)
        self.assertEqual(s.state, "ended")
        self.assertIn(ver.VERDICT_ENDED, [v[1] for v in s.verdicts])


class TestEchoAndFinal(unittest.TestCase):
    def echo(self, counter, d):
        return pv.notice_page(K, pv.EchoInput(0, counter, d))

    def test_echo_for_k_after_k_plus_one_was_sent(self):
        s = session(sent=[(1, "keepalive", T0), (2, "keepalive", T0 + 5)],
                    next_counter=3)
        d = 1000 * 128 + 10
        out = judge(s, self.echo(1, d), 1001, arrival=T0 + 100_000)
        self.assertEqual(out[0].result, ver.VERIFIED)
        self.assertEqual(s.confirmed, 1)
        self.assertEqual(s.echo_time[1], d)

    def test_echo_replayed_against_a_later_counter_fails(self):
        sent = [(c, "keepalive", T0) for c in range(1, 11)]
        s = session(sent=sent, next_counter=11)
        out = judge(s, self.echo(1, 1000 * 128), 1001)
        self.assertEqual(out[0].result, ver.FAILED)  # bits select 9
        self.assertEqual(out[0].tried[0][0], 9)

    def test_echo_for_a_set_T_counter_is_not_evaluated(self):
        s = session(sent=[(1, "set_t", T0)], next_counter=2)
        out = judge(s, self.echo(1, 1000 * 128), 1001)
        self.assertEqual(out[0].result, ver.NOT_EVALUATED)
        self.assertEqual(s.f_used, 0)

    def test_echo_flipped_field_fails(self):
        s = session(sent=[(1, "keepalive", T0)], next_counter=2)
        page = bytearray(self.echo(1, 1000 * 128))
        page[2] ^= 4
        self.assertEqual(judge(s, bytes(page), 1001)[0].result, ver.FAILED)

    def test_final_page_waits_for_the_close_echo(self):
        s = session(sent=[(3, "close", T0)], next_counter=4, close_counter=3)
        d = 1003 * 128 + 5
        final = pv.notice_page(K, pv.FinalInput(0, 3, d, 51_500, 4))
        out = judge(s, final, 1003, arrival=T0 + 10)
        self.assertEqual(out[0].result, ver.HELD)
        out = s.on_page(self.echo(3, d), T0 + 20)
        self.assertEqual([o.result for o in out], [ver.VERIFIED, ver.VERIFIED])
        self.assertEqual(out[1].kind, "final")
        self.assertEqual(out[1].evaluations, 1)
        self.assertEqual(s.final["accumulator"], 51_500)


class TestTimeMapping(unittest.TestCase):
    def test_drift_widens_with_age_in_both_directions(self):
        m = ver.TimeMapping(500)
        m.add_lower(100, T0)
        self.assertEqual(m.lo(T0), 100)
        self.assertEqual(m.lo(T0 + 10 * ver.US), 100 - 5000)
        self.assertEqual(m.lo(T0 - 10 * ver.US), 100 - 5000)

    def test_dominated_bounds_are_dropped(self):
        m = ver.TimeMapping(500)
        m.add_upper(1000, T0)
        m.add_upper(900, T0 + 1000)
        self.assertEqual(m.uppers, [(900, T0 + 1000)])
        m.add_upper(950, T0 + 2 * ver.US)    # not dominated: 900 + 1000
        self.assertEqual(len(m.uppers), 2)

    def test_an_empty_interval_is_a_fault(self):
        m = ver.TimeMapping(500)
        m.add_upper(0, T0)
        self.assertTrue(m.add_lower(-10, T0))
        self.assertFalse(m.add_lower(10, T0))
        self.assertTrue(m.empty)

    def test_clock_out_of_policy_verdict(self):
        s = session(sent=[(1, "keepalive", T0 + 50 * ver.US)],
                    next_counter=2)
        s.mapping.add_upper(T0 - 1000 * TICK_US, T0)
        s.set_d_hi(T0 + 60 * ver.US, 1100 * 128)
        # An echo whose time says the device was 30 s behind the bracket.
        d = 1000 * 128 + 6 * 128
        page = pv.notice_page(K, pv.EchoInput(0, 1, d))
        out = s.on_page(page, T0 + 60 * ver.US)
        self.assertEqual(out[0].result, ver.VERIFIED)
        self.assertTrue(s.clock_fault)
        self.assertIn(ver.VERDICT_CLOCK, [v[1] for v in s.verdicts])

    def test_opening_tick_1_9_s_before_the_send_is_no_fault(self):
        """12.2.5: the opening bracket is widened by one tick plus one
        channel period on the early side."""
        s = ver.VerifierSession.restored(
            k_d2v=K, slot=0, equipment=pv.CLASS_TRAINER, b=500, t_a=500,
            a_b=0, e_b=0, t_sched=[(0, 3)])
        send = T0
        tick_instant = send - 1_900_000          # tick boundary, server us
        offset = tick_instant - 500 * TICK_US
        s._bracket(send, send + 3 * ver.US, 500)
        # An honest echo: accepted 0.5 s after its send, arrives 0.1 s on.
        ks = send + 10 * ver.US
        s.sent[1] = ver.Sent(1, 0, 0, b"", ks, "keepalive")
        s.next_counter = 2
        d = (ks + 500_000 - offset) // ver.US_PER_C64
        out = s.on_page(pv.notice_page(K, pv.EchoInput(0, 1, d)),
                        ks + 600_000)
        self.assertEqual(out[0].result, ver.VERIFIED)
        self.assertFalse(s.clock_fault)

    def test_R185_boot_hi_is_the_opening_bracket_at_tick_zero(self):
        """R185: the boot began no later than the opening's arrival less
        its signed tick's span, plus the drift bound over that span."""
        from types import SimpleNamespace
        for carriage, us_per_tick in ((ver.ANT, 2_000_000),
                                      (ver.BLE, 1_000_000)):
            with self.subTest(us_per_tick=us_per_tick):
                s = session(carriage=carriage)
                self.assertIsNone(s.boot_hi())
                s.opening = SimpleNamespace(
                    manifest=SimpleNamespace(tick=150))
                s.open_arrival = T0
                d = 150 * us_per_tick
                widen = -(-d * 500 // 10 ** 6)          # 500 ppm, rounded up
                self.assertEqual(widen, d // 2000)
                self.assertEqual(s.mapping.widen(d), widen)
                self.assertEqual(s.boot_hi(), T0 - d + widen)
                # The sound bound: a device running 500 ppm fast that
                # counted exactly d by T0 booted at T0 - d / (1 + 500e-6),
                # no later than boot_hi.
                self.assertLessEqual(T0 - d * 10 ** 6 // (10 ** 6 + 500),
                                     s.boot_hi())
                # A clock out of policy broke the drift bound: no bound.
                s.verdicts.append((T0, ver.VERDICT_CLOCK, "test"))
                self.assertIsNone(s.boot_hi())

    def test_a_notice_effective_tick_never_bounds_the_mapping(self):
        s = session(start_verified=False, any_checkpoint=False)
        s.set_d_hi(T0, 1000 * 128)
        before = (list(s.mapping.lowers), list(s.mapping.uppers))
        s.on_page(pv.notice_page(K, pv.TChangeInput(0, 1008, 0, 0, 0, 0)),
                  T0)
        self.assertEqual((s.mapping.lowers, s.mapping.uppers), before)

    def test_forged_echoes_never_move_the_mapping(self):
        """A relay can delay an echo (widening the interval) but cannot move
        it: a forged echo fails its MAC and adds no bound."""
        s = session(sent=[(1, "keepalive", T0)], next_counter=2,
                    policy=ver.VerifierPolicy(F=64))
        s.set_d_hi(T0 + ver.US, 1000 * 128)
        before = (list(s.mapping.lowers), list(s.mapping.uppers))
        for n in range(20):
            page = bytearray(pv.notice_page(K, pv.EchoInput(
                0, 1, 1000 * 128 - 64 * n)))
            page[4:8] = n.to_bytes(4, "little")
            s.buffering = None
            out = s.on_page(bytes(page), T0 + ver.US)
            self.assertEqual(out[0].result, ver.FAILED)
        self.assertEqual((s.mapping.lowers, s.mapping.uppers), before)
        self.assertEqual(s.confirmed, 0)

    def test_a_repeated_keepalive_never_moves_the_lower_bound(self):
        s = session()
        s.set_d_hi(T0, 1000 * 128)
        sent = s.control(pv.SUBOP_KEEPALIVE, 0, T0 + ver.US)
        payload = s.repeat(sent.counter, T0 + 5 * ver.US)
        self.assertEqual(payload, sent.payload)
        self.assertEqual(s.sent[1].first_send, T0 + ver.US)


class TestServerCounterRules(unittest.TestCase):
    def test_six_ahead(self):
        s = session()
        for _ in range(6):
            s.control(pv.SUBOP_KEEPALIVE, 0, T0)
        self.assertFalse(s.can_advance())
        with self.assertRaises(ver.SessionError):
            s.control(pv.SUBOP_KEEPALIVE, 0, T0)
        self.assertEqual(s.pending_frame().counter, 6)
        s._confirm(3)
        self.assertTrue(s.can_advance())

    def test_past_six_ahead_only_the_newest_frame_is_repeated(self):
        """12.1.10 (65cbc230): the server repeats its most recently sent
        frame, never an older unconfirmed one."""
        s = session()
        for _ in range(6):
            s.control(pv.SUBOP_KEEPALIVE, 0, T0)
        self.assertEqual(s.repeat(6, T0), s.sent[6].payload)
        with self.assertRaises(ver.SessionError):
            s.repeat(1, T0)

    def test_set_T_rules(self):
        s = session(any_checkpoint=False)
        with self.assertRaises(ver.SessionError):
            s.control(pv.SUBOP_SET_T, 2, T0)     # before the first checkpoint
        s.any_checkpoint = True
        s.control(pv.SUBOP_SET_T, 2, T0)
        with self.assertRaises(ver.SessionError):
            s.control(pv.SUBOP_SET_T, 3, T0)     # one at a time

    def test_unconfirmed_survives_old_T_until_event_3(self):
        s = session(b=1000, t_a=1000)
        set_t = s.control(pv.SUBOP_SET_T, 2, T0)
        # Old-T checkpoints alone prove nothing.
        for t in (1001, 1002, 1003):
            judge(s, ckpt(t, 0, 50_000 + 500 * (t - 1000), 4), t)
        self.assertEqual(s.pending_t, (set_t.counter, 2))
        ka = s.control(pv.SUBOP_KEEPALIVE, 0, T0)
        s.echo_time[ka.counter] = 1003 * 128
        judge(s, ckpt(1007, 0, 53_500, 4), 1007)
        self.assertEqual(s.pending_t, (set_t.counter, 2))   # 1007 is not > 1007
        judge(s, ckpt(1008, 0, 54_000, 4), 1008)
        self.assertIsNone(s.pending_t)

    def test_close_keeps_a_set_T_candidate_then_release_then_nothing(self):
        """R80: a close cancels only grants not yet in effect, so the
        verifier keeps an unconfirmed set T as a candidate for checkpoints
        still in flight."""
        s = session()
        s.control(pv.SUBOP_SET_T, 1, T0)
        close = s.control(pv.SUBOP_CLOSE, 0, T0)
        self.assertEqual(s.pending_t, (1, 1))
        with self.assertRaises(ver.SessionError):
            s.control(pv.SUBOP_KEEPALIVE, 0, T0)
        with self.assertRaises(ver.SessionError):
            s.control(pv.SUBOP_CLOSE, 0, T0)     # before the close arrived
        s.close = object()
        rel = s.control(pv.SUBOP_CLOSE, 0, T0)
        self.assertEqual(rel.counter, close.counter + 1)
        self.assertEqual(rel.kind, "release")
        with self.assertRaises(ver.SessionError):
            s.control(pv.SUBOP_CLOSE, 0, T0)

    def test_spare_sub_op_is_never_sent(self):
        with self.assertRaises(ver.SessionError):
            session().control(pv.SUBOP_SPARE, 0, T0)

    def test_control_payload_is_the_mac_of_the_full_counter(self):
        s = session()
        sent = s.control(pv.SUBOP_KEEPALIVE, 0, T0)
        good = pv.SessionCtl.build(KV, pv.ControlInput(0, 0, 0, 1))
        self.assertEqual(sent.payload, good.payload())


def forged_final(n, slot=0):
    return bytes([pv.PAGE_SESSION, 0x80 | (slot << 6) | 0x30, n & 0xFF,
                  (n >> 8) & 0xFF]) + n.to_bytes(4, "little")


class TestFixRound1(unittest.TestCase):
    def forged(self, tick, n):
        page = bytearray(ckpt(tick, 0, 50_000, 4))
        page[4:8] = n.to_bytes(4, "little")
        return bytes(page)

    def test_R74_exhausted_R_denies_every_session_at_once(self):
        """An exhausted R denies the other slot's session and a reopen at
        once; their pages are not evaluated and cost nothing."""
        pol = ver.VerifierPolicy(F=16, R=3)
        budget = ver.EntrantBudget(pol.R)
        a, b = session(policy=pol), session(slot=1, policy=pol)
        a.budget = b.budget = budget
        for i in range(3):
            a.buffering = None
            judge(a, self.forged(1001, 40 + i), 1001)
        self.assertTrue(a.denied)
        self.assertTrue(b.denied)
        out = judge(b, ckpt(1001, 0, 50_500, 4, slot=1), 1001)
        self.assertEqual(out[0].result, ver.IGNORED)
        self.assertEqual(b.f_used, 0)
        self.assertEqual(budget.used, 3)
        self.assertIn(ver.VERDICT_DENIED, [v[1] for v in b.verdicts])

    def test_M1_forged_finals_are_capped_and_stop_at_F(self):
        s = session(sent=[(3, "close", T0)], next_counter=4, close_counter=3)
        s.set_d_hi(T0, 1003 * 128 + 64)
        for n in range(500):
            out = s.on_page(forged_final(n), T0 + n)
            self.assertEqual(out[0].result, ver.HELD)
        self.assertEqual(len(s.held_finals), s.p.buffer_pages)
        self.assertEqual(s.f_used, 0)
        d = 1003 * 128 + 5
        out = s.on_page(pv.notice_page(K, pv.EchoInput(0, 3, d)), T0 + 600)
        self.assertEqual(out[0].result, ver.VERIFIED)
        self.assertEqual(s.f_used, s.p.F)
        self.assertTrue(s.denied)
        self.assertEqual(sum(1 for o in out if o.charged), s.p.F)
        self.assertEqual(s.released_finals, [])

    def test_R78_a_late_state_notice_resolves_below_e_b(self):
        """Effective at or before b: [e_b - 63, e_b]; the old window
        [e_b - 32, e_b + 31] would resolve epoch e_b - 40 as e_b + 24."""
        s = session(e_b=100, b=1000)
        out = judge(s, notice(pv.StateInput(0, 990, 60)), 1000)
        self.assertEqual(out[0].result, ver.VERIFIED)
        self.assertEqual(out[0].detail["epoch"], 60)
        s = session(e_b=100, b=1000)
        out = judge(s, notice(pv.StateInput(0, 1003, 120)), 1000)
        self.assertEqual(out[0].detail["epoch"], 120)

    def test_R82_a_final_page_beyond_two_wraps_is_resolution_not_met(self):
        s = session(t_a=1000, b=1000, sent=[(3, "close", T0)],
                    next_counter=4, close_counter=3)
        d = (1000 + 60) * 128                       # 120 s at 1,500 W
        s.echo_time[3] = d
        s.set_d_hi(T0, d + 64)
        out = s.on_page(pv.notice_page(K, pv.FinalInput(
            0, 3, d, 50_000 + 200_000, 4)), T0)
        self.assertEqual(out[0].result, ver.NOT_EVALUATED)
        self.assertEqual(out[0].reason, ver.VERDICT_RESOLUTION)
        self.assertEqual(s.f_used, 0)
        self.assertTrue(s.unresolved)

    def test_L6_only_the_start_notice_goes_first(self):
        s = session(start_verified=False, any_checkpoint=False,
                    t_sched=[(0, 0)], pending_t=(4, 1),
                    sent=[(4, "set_t", T0)], next_counter=5)
        s.set_d_hi(T0, 1000 * 128 + 64)
        start = notice(pv.TChangeInput(0, 1001, 0, 0, 0, 0))
        grant = notice(pv.TChangeInput(0, 1002, 1, 0, 0, 4))
        cp = ckpt(1001, 0, 50_500, 4)
        s.buffering = "reanchor"
        s.buffer = [(T0, grant), (T0, cp), (T0, start)]
        out = s._end_buffering(T0)
        # Type-1 pages are judged in arrival order until one verifies as
        # the start notice (each an ordinary, budgeted evaluation).
        self.assertEqual([o.kind for o in out],
                         ["t_change", "start", "checkpoint"])

    def test_L2_a_close_before_the_opening_is_refused(self):
        s = session()
        res = s.on_close_object(bytes(127), T0)
        self.assertFalse(res.valid)

    def test_R79_close_on_a_denied_session_is_not_evaluated(self):
        s = session(policy=ver.VerifierPolicy(F=1))
        judge(s, self.forged(1001, 9), 1001)
        self.assertTrue(s.denied)
        s.opening = object()
        res = s.on_close_object(bytes(127), T0)
        self.assertEqual(res.reasons, ("session-denied",))

    def test_round2_closed_judges_only_its_own_echo_and_final(self):
        s = session(sent=[(2, "keepalive", T0), (3, "close", T0)],
                    next_counter=4, close_counter=3)
        s.set_d_hi(T0, 1003 * 128 + 64)
        s.state = "closed"
        out = s.on_page(pv.notice_page(K, pv.EchoInput(0, 2, 1000 * 128)),
                        T0)
        self.assertEqual(out[0].result, ver.IGNORED)     # not the close's
        d = 1003 * 128 + 5
        out = s.on_page(pv.notice_page(K, pv.EchoInput(0, 3, d)), T0)
        self.assertEqual(out[0].result, ver.VERIFIED)
        out = s.on_page(pv.notice_page(K, pv.FinalInput(0, 3, d, 51_000, 4)),
                        T0)
        self.assertEqual(out[0].result, ver.VERIFIED)
        self.assertEqual(s.state, "ended")
        self.assertEqual(s.on_page(forged_final(8), T0)[0].result,
                         ver.IGNORED)
        self.assertEqual(s.f_used, 0)

    def test_round2_R74_reported_on_every_session(self):
        budget = ver.EntrantBudget(2)
        a, b = session(), session(slot=1)
        a.budget = b.budget = budget
        budget.used = 2
        self.assertEqual(b.verdict(), ver.VERDICT_DENIED)
        self.assertEqual(b.summary(T0)["verdict"], ver.VERDICT_DENIED)

    def test_worst_verdict(self):
        s = session()
        s._verdict(T0, ver.VERDICT_CLOSED)
        s._verdict(T0, ver.VERDICT_CLOCK)
        self.assertEqual(s.verdict(), ver.VERDICT_CLOCK)

    def test_fetch_timeout(self):
        s = session()
        s._request_fetch("settings", T0)
        s.fetch_sent(b"n" * 16, T0)
        s.poll(T0 + 149 * ver.US)
        self.assertIsNotNone(s.fetch_inflight)
        s.poll(T0 + 151 * ver.US)
        self.assertIsNone(s.fetch_inflight)
        self.assertTrue(s.wants()["fetch"])

    def test_log_is_bounded_and_t_at_guarded(self):
        s = session()
        for i in range(ver.LOG_MAX + 10):
            s._note(T0, "x", i)
        self.assertEqual(len(s.log), ver.LOG_MAX)
        s.t_sched = []
        self.assertIsNone(s.t_at(5))


class FakeClose:
    """Stands in for a verified close (trust.StatementResult) where only
    its presence matters."""

    statement = None


def closed_session(**kw):
    """A restored session in the closed state: close counter 3 sent at T0,
    its close verified at T0 (verdict "closed", close hold from T0)."""
    s = session(sent=[(2, "keepalive", T0), (3, "close", T0)],
                next_counter=4, close_counter=3, **kw)
    s.set_d_hi(T0, 1003 * 128 + 64)
    s.state = "closed"
    s.close = FakeClose()
    s.close_problems_of = lambda st, arrival: []
    s.close_hold_until = T0 + ver.CLOSE_HOLD_US
    s._verdict(T0, ver.VERDICT_CLOSED)
    return s


class TestFixRound3(unittest.TestCase):
    """Package 4bv3: rulings R84, R85 and R87 (prov-m1-rulings-r5)."""

    D = 1003 * 128 + 5

    def test_R85_a_charge_after_the_close_ends_judging_verdict_kept(self):
        """The close verified, its echo and final page lost and the
        release withheld (reviewer probe r2_a): the first junk page that
        fails is charged once, ends the judging and leaves "closed"; the
        finish is "resolution not met". Before R85, 16 junk pages turned
        the verified close into "verification denied"."""
        s = closed_session()
        junk = pv.notice_page(bytes(16), pv.EchoInput(0, 3, self.D))
        out = s.on_page(junk, T0 + 1)
        self.assertEqual(out[0].result, ver.FAILED)
        self.assertTrue(out[0].charged)
        self.assertEqual(s.state, "ended")
        self.assertEqual(s.verdict(), ver.VERDICT_CLOSED)
        self.assertFalse(s.denied)
        self.assertEqual(s.finish(), ver.VERDICT_RESOLUTION)
        for n in range(40):
            self.assertEqual(s.on_page(forged_final(n), T0 + 2 + n)[0]
                             .result, ver.IGNORED)
        genuine = pv.notice_page(K, pv.EchoInput(0, 3, self.D))
        self.assertEqual(s.on_page(genuine, T0 + 50)[0].result, ver.IGNORED)
        self.assertEqual((s.f_used, s.budget.used), (1, 1))
        self.assertEqual(s.verdict(), ver.VERDICT_CLOSED)

    def test_R85_a_failed_final_after_the_echo_ends_judging(self):
        s = closed_session()
        s.on_page(pv.notice_page(K, pv.EchoInput(0, 3, self.D)), T0)
        self.assertEqual(s.finish(), "pending")
        out = s.on_page(forged_final(7), T0)
        self.assertEqual(out[0].result, ver.FAILED)
        self.assertEqual(s.state, "ended")
        out = s.on_page(pv.notice_page(K, pv.FinalInput(
            0, 3, self.D, 51_000, 4)), T0)
        self.assertEqual(out[0].result, ver.IGNORED)
        self.assertEqual(s.verdict(), ver.VERDICT_CLOSED)
        self.assertEqual(s.finish(), ver.VERDICT_RESOLUTION)
        self.assertEqual(s.f_used, 1)

    def test_R85_a_verified_finish(self):
        s = closed_session()
        s.on_page(pv.notice_page(K, pv.EchoInput(0, 3, self.D)), T0)
        s.on_page(pv.notice_page(K, pv.FinalInput(0, 3, self.D, 51_000, 4)),
                  T0)
        self.assertEqual(s.state, "ended")
        self.assertEqual(s.finish(), "verified")

    def test_R85_unwanted_page_falls_through_to_the_opening_session(self):
        """Reviewer probe p_swallow: an old session closed in slot 0 (close
        verified, echo and final lost, no release) and a successor opening.
        The successor's start notice reaches the successor's buffer instead
        of being returned "ignored" by the closed session; the close's own
        echo still goes to the closed session."""
        budget = ver.EntrantBudget(64)
        dv = ver.DeviceVerifier(budget)
        old = dv.add(closed_session())
        new = dv.add(ver.VerifierSession(
            cert=None, serving=pv.NO_SIBLING, verifier_d=1,
            context_hash=bytes(15), requested_t=3))
        new.open_sent(T0 + 100 * ver.US)
        start = pv.notice_page(KV, pv.TChangeInput(0, 2000, 3, 0, 0, 0))
        out = dv.on_page(start, T0 + 150 * ver.US)
        self.assertEqual([o.result for o in out], [ver.BUFFERED])
        self.assertEqual(new.buffer, [(T0 + 150 * ver.US, start)])
        self.assertEqual(old.state, "closed")
        echo = pv.notice_page(K, pv.EchoInput(0, 3, self.D))
        out = dv.on_page(echo, T0 + 151 * ver.US)
        self.assertEqual([o.result for o in out], [ver.VERIFIED])
        self.assertEqual(len(new.buffer), 1)
        self.assertEqual(old.f_used + new.f_used + budget.used, 0)

    def test_R85_a_closed_session_ends_when_the_close_hold_passes(self):
        s = closed_session()
        s.poll(T0 + ver.CLOSE_HOLD_US - 1)
        self.assertEqual(s.state, "closed")
        s.poll(T0 + ver.CLOSE_HOLD_US)
        self.assertEqual(s.state, "ended")
        self.assertEqual(s.verdict(), ver.VERDICT_CLOSED)
        self.assertEqual(s.finish(), ver.VERDICT_RESOLUTION)
        s = closed_session()
        out = s.on_page(pv.notice_page(K, pv.EchoInput(0, 3, self.D)),
                        T0 + ver.CLOSE_HOLD_US)
        self.assertEqual(out[0].result, ver.IGNORED)
        self.assertEqual(s.state, "ended")
        # Routed: past the hold the closed session takes nothing, even the
        # page it wanted; the opening session buffers it.
        dv = ver.DeviceVerifier(ver.EntrantBudget(64))
        old = dv.add(closed_session())
        new = dv.add(ver.VerifierSession(
            cert=None, serving=pv.NO_SIBLING, verifier_d=1,
            context_hash=bytes(15), requested_t=3))
        new.open_sent(T0 + 299 * ver.US)
        echo = pv.notice_page(K, pv.EchoInput(0, 3, self.D))
        out = dv.on_page(echo, T0 + ver.CLOSE_HOLD_US + 1)
        self.assertEqual(old.state, "ended")
        self.assertEqual([o.result for o in out], [ver.BUFFERED])

    def test_R84_a_close_verified_before_R_is_exhausted_keeps_its_verdict(
            self):
        """R exhausted by another session: a session whose close verified
        earlier keeps "closed" (and stops judging if still closed); a
        session open at the moment, and one closed without a verified
        close, are denied, as R74 says."""
        pol = ver.VerifierPolicy(F=16, R=3)
        budget = ver.EntrantBudget(pol.R)
        done = closed_session(policy=pol)
        done.end("echo and final page verified", T0)
        pending = closed_session(policy=pol, slot=1)
        live = session(policy=pol, slot=1)
        for x in (done, pending, live):
            x.budget = budget
        budget.used = 3
        self.assertEqual(done.verdict(), ver.VERDICT_CLOSED)
        self.assertFalse(done.denied)
        self.assertEqual(live.verdict(), ver.VERDICT_DENIED)
        self.assertTrue(live.denied)
        out = pending.on_page(pv.notice_page(K, pv.EchoInput(
            1, 3, self.D), ), T0 + 1)
        self.assertEqual(out[0].result, ver.IGNORED)
        self.assertEqual(pending.state, "ended")
        self.assertEqual(pending.verdict(), ver.VERDICT_CLOSED)
        self.assertEqual(pending.finish(), ver.VERDICT_RESOLUTION)
        self.assertEqual(pending.summary(T0)["verdict"], ver.VERDICT_CLOSED)
        later = session(policy=pol)
        later.budget = budget
        self.assertEqual(later.verdict(), ver.VERDICT_DENIED)

    def test_R84_the_finish_is_settled_the_moment_R_runs_out(self):
        """An exempt closed session that has seen no page or poll since R
        ran out already reads "resolution not met", not "pending"."""
        budget = ver.EntrantBudget(3)
        s = closed_session()
        s.budget = budget
        self.assertEqual(s.finish(), "pending")
        budget.used = 3
        self.assertEqual(s.state, "closed")
        self.assertEqual(s.finish(), ver.VERDICT_RESOLUTION)
        self.assertEqual(s.summary(T0)["finish"], ver.VERDICT_RESOLUTION)
        self.assertEqual(s.verdict(), ver.VERDICT_CLOSED)

    def wide_session(self):
        """A session whose mapping is 70 s wide (the T = 2 s index span is
        64 s) and whose one tighten already failed: checkpoints are not
        evaluated, each is "resolution not met" (V8)."""
        s = session()
        s.mapping.add_lower(T0 - (1010 * 128 + 64) * ver.US_PER_C64, T0)
        s.mapping.add_upper(T0 - (1010 * 128 + 64) * ver.US_PER_C64
                            + 70 * ver.US, T0)
        s.tighten_failed = True
        self.assertTrue(s.wide(T0))
        return s

    def test_R87_one_unresolved_entry_per_distinct_page_on_the_wide_path(
            self):
        """Reviewer probe r2_c: 6,000 copies of one junk checkpoint filled
        the 4,096-entry cap and hid every later genuine page."""
        s = self.wide_session()
        junk = ckpt(1004, 0, 52_000, 4, key=bytes(16))
        for i in range(6000):
            out = s.on_page(junk, T0 + i)
            self.assertEqual(out[0].reason, ver.VERDICT_RESOLUTION)
        self.assertEqual(len(s.unresolved), 1)
        self.assertEqual(s.unresolved_pages, 1)
        s.on_page(ckpt(1006, 0, 53_000, 4), T0 + 7000)
        self.assertEqual(len(s.unresolved), 2)
        self.assertEqual(s.unresolved_pages, 2)
        self.assertFalse(s.summary(T0)["unresolved_overflow"])
        self.assertEqual(s.f_used, 0)

    def test_R87_unresolved_is_bounded_with_an_overflow_flag(self):
        old = ver.UNRESOLVED_MAX
        ver.UNRESOLVED_MAX = 8
        try:
            s = self.wide_session()
            for n in range(20):
                page = bytearray(ckpt(1004, 0, 52_000, 4))
                page[4:8] = n.to_bytes(4, "little")
                s.on_page(bytes(page), T0 + n)
            self.assertEqual(len(s.unresolved), 8)
            self.assertEqual(len(s.unresolved_seen), 8)
            self.assertEqual(s.unresolved_pages, 8)
            self.assertTrue(s.unresolved_overflow)
            self.assertTrue(s.summary(T0)["unresolved_overflow"])
            # The R82 path shares the bound: distinct forged finals past
            # two wraps never grow unresolved_seen past it.
            s = session(t_a=1000, b=1000, sent=[(3, "close", T0)],
                        next_counter=4, close_counter=3)
            d = (1000 + 60) * 128
            s.echo_time[3] = d
            s.set_d_hi(T0, d + 64)
            for n in range(50):
                out = s.on_page(forged_final(n), T0 + n)
                self.assertEqual(out[0].reason, ver.VERDICT_RESOLUTION)
            self.assertEqual(len(s.unresolved_seen), 8)
            self.assertEqual(len(s.unresolved), 8)
            self.assertTrue(s.summary(T0)["unresolved_overflow"])
            self.assertEqual(s.f_used, 0)
        finally:
            ver.UNRESOLVED_MAX = old


def notice(mi):
    return pv.notice_page(K, mi)


BANNED = ("ant_provenance_model", "ant_provenance_session",
          "ant_provenance_rig", "ant_race_scorer", "ant_provenance_fixtures",
          "gen_provenance_vectors", "gen_provenance_set2",
          "gen_provenance_examples", "test_radiant_p256")


def _imports(name):
    tree = ast.parse((REPO / "tools" / (name + ".py"))
                     .read_text(encoding="utf-8"))
    out = {a.name for n in ast.walk(tree)
           if isinstance(n, ast.Import) for a in n.names}
    out |= {n.module for n in ast.walk(tree)
            if isinstance(n, ast.ImportFrom) and n.module}
    return {m for m in out if (REPO / "tools" / (m + ".py")).exists()}


class TestIndependence(unittest.TestCase):
    def test_the_verifier_never_imports_the_device_side(self):
        """Independent readings (plan): the verifier is written apart from
        the device model, the session layer, the scorer and every module
        that publishes private keys, directly or through any import."""
        seen, todo = set(), ["ant_provenance_verifier"]
        while todo:
            m = todo.pop()
            if m in seen:
                continue
            seen.add(m)
            todo.extend(_imports(m))
        for banned in BANNED:
            self.assertNotIn(banned, seen)


if __name__ == "__main__":
    unittest.main()
