#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests for tools/ant_provenance_model.py (provenance package 4a-model).

    python -m unittest tools.test_ant_provenance_model   (from the repo root)

Each test asserts a rule of docs/radiant-provenance-spec.md section 12 with
expected values worked out from the text (not read back from the model):
the energy rule and E(X), the latch's four instants, the epoch and
calibration age, the three statement subtypes, every transport rule of
12.3.2 to 12.3.10, the ranking of 12.3.8, the FE-C group of 12.3.11 (race
acceptance case 23) and C1 to C5 of 12.3.12.
"""

from __future__ import annotations

import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_model as model  # noqa: E402
import gen_provenance_vectors as gen  # noqa: E402

S = model.SECOND
TICK = model.TICK
FEC = model.FEC_PERIOD
NONCE = bytes(range(16))
CTX = bytes(range(200, 215))


class Rec(model.SessionHooks):
    """Records the transport's calls; admission answers queued by tests."""

    def __init__(self):
        self.calls = []
        self.admissions = []
        self.open = False
        self.latches = []
        self.states = {0: "free", 1: "free"}

    def admit(self, device, req, at):
        return self.admissions[0] if self.admissions else None   # a query

    def ephemeral_key(self, device, slot, at):
        return gen.vector_key("device-ephemeral-%d" % slot)

    def session_opened(self, device, slot, st, open_hash, keys, req, at):
        self.admissions.pop(0)
        self.states[slot] = "opening"
        self.calls.append(("opened", slot, st, open_hash, keys))

    def slot_state(self, device, slot):
        return self.states[slot]

    def session_ctl(self, device, frame, ctl, at):
        self.calls.append(("ctl", ctl))

    def first_pass_done(self, device, slot, at):
        self.states[slot] = "open"
        self.calls.append(("first_pass_done", slot, at))

    def close_expired(self, device, slot, at):
        self.calls.append(("close_expired", slot, at))

    def sessions_open(self, device):
        return self.open

    def on_latch(self, device, latched):
        self.latches.append(latched)


def device(hooks=None, U=FEC, params=None, **state):
    return model.Device(gen.identity(), gen.trainer_state(**state),
                        update_period=U, params=params,
                        hooks=hooks or Rec())


def get_cert(tid):
    return pv.split_request(pv.OP_GET_CERT, tid, bytes(5))


def get_statement(tid, nonce=NONCE):
    return pv.split_request(pv.OP_GET_STATEMENT, tid,
                            pv.get_statement_payload(nonce))


def resend(tid, kind, toggle, mask, slot=0, h=0):
    return pv.split_request(pv.OP_RESEND, tid,
                            pv.Resend(kind, toggle, slot, mask, h).payload())


def open_session(tid, which=0, t_code=3):
    xy = pv.raw_of(gen.vector_key("verifier-ephemeral-%d" % which))
    return pv.split_request(pv.OP_OPEN_SESSION, tid,
                            pv.OpenSession(xy, t_code, CTX).payload())


def rx(dev, frames, at):
    for f in frames:
        dev.receive(f, at)


def pump(dev, start, count, period=FEC, ok=True):
    """Offer `count` provenance slots; returns [(at, page or None)]."""
    out = []
    for i in range(count):
        at = start + i * period
        page = dev.claim(at)
        dev.sent(ok, at)
        out.append((at, page))
    return out


def pages(out):
    return [p for _, p in out if p is not None]


def statuses(out):
    res = []
    for p in pages(out):
        if p[0] == pv.PAGE_TRANSFER and (p[1] >> 6) == pv.KIND_STATUS:
            s = pv.StatusFrame.decode(p)
            res.append((s.status, s.request_op_byte, s.detail))
    return res


def object_frames(out, kind):
    return [p for p in pages(out) if p[0] == pv.PAGE_TRANSFER
            and (p[1] >> 6) == kind]


# ── Energy (12.1.8) ─────────────────────────────────────────────────────────


class TestEnergy(unittest.TestCase):
    def test_three_watts_for_an_hour(self):
        """3 W fed as 8182/32768 s updates for one hour totals 10 800 J to
        within one joule (the measured dt, never a nominal 0.25 s)."""
        e = model.EnergyModel()
        t, end = 0, 3600 * S
        while t + 8182 <= end:
            t += 8182
            e.credit(model.Update(t, t, 8182, 3))
        total = e.at(t)
        self.assertEqual(e.raw_total, 3 * t)       # exact time integral
        self.assertLessEqual(abs(total - 10800), 1)
        # A nominal 0.25 s per update would have credited 3 * 0.25 * n.
        n = t // 8182
        self.assertNotEqual(int(3 * 0.25 * n), total)

    def test_e_of_x_apportions_the_straddling_update(self):
        e = model.EnergyModel()
        e.credit(model.Update(S, S, S, 100))           # [0, 1 s] at 100 W
        e.credit(model.Update(3 * S, 3 * S, 2 * S, 300))  # [1 s, 3 s]
        self.assertEqual(e.at(S), 100)
        self.assertEqual(e.at(2 * S), 400)              # half of 600 J
        self.assertEqual(e.at(2 * S + S // 2), 550)
        self.assertEqual(e.at(10 * S), 700)
        self.assertEqual(e.raw_at(S // 2), 50 * S)

    def test_coast_and_single_stroke_no_spike(self):
        """Pedalling, a 10 s coast, one stroke: an event-driven meter credits
        each revolution's power over its own duration, nothing in the coast,
        and the stroke after the coast adds only its own revolution."""
        e = model.EnergyModel()
        t = 0
        for _ in range(10):                           # 1 s revolutions, 200 W
            t += S
            e.credit(model.Update(t, t, S, 200))
        before = e.at(t)
        self.assertEqual(before, 2000)
        for x in range(t, t + 10 * S, S // 4):
            self.assertEqual(e.at(x), before)          # coast: flat
        t += 10 * S + S                               # one 1 s stroke
        e.credit(model.Update(t, t, S, 250))
        self.assertEqual(e.at(t), 2250)
        self.assertEqual(e.at(t - S // 2), 2125)
        with self.assertRaises(ValueError):           # never overlaps
            e.credit(model.Update(t, t, 2 * S, 1))

    def test_delayed_work_queue_and_second_channel(self):
        """Updates processed late (a delayed work queue) credit the same
        energy, measured on the hardware clock; a sibling channel shares the
        one accumulator, so enabling it changes no total."""
        def run(delay, sibling):
            dev = model.Device(gen.identity(gen.SIBLING if sibling
                                            else pv.NO_SIBLING),
                               gen.trainer_state(), update_period=8182)
            end = 0
            for i in range(1, 200):
                end = i * 8182
                dev.update(end + delay, 250, 8182, end)
            dev.latch_crossed(end + delay)
            return [(lt.tick, lt.energy) for lt in dev.latched.values()]
        base = run(0, True)
        self.assertEqual(run(3000, True), base)
        self.assertEqual(run(0, False), base)
        self.assertEqual(base[1], (1, 500))           # 250 W x 2 s exactly

    def test_distance_class_credits_centimetres(self):
        e = model.EnergyModel()
        e.credit(model.Update(2 * S, 2 * S, 2 * S, 350))   # 3.5 m/s, 2 s
        self.assertEqual(e.at(2 * S), 700)
        self.assertEqual(e.at(S), 350)


# ── The latch (12.1.8) ──────────────────────────────────────────────────────


class TestLatch(unittest.TestCase):
    def test_rule1_measuring_device_latches_exact_energy(self):
        """Updates every 0.25 s at 200 W that straddle B(1) (offset 0.1 s):
        E(B(1)) is exactly 400 J, taken at the straddling update."""
        dev = device(U=FEC)
        off = seconds(0.1)
        t = off
        dev.update(t, 200, off)
        while t < 3 * TICK:
            t += FEC
            dev.update(t, 200, FEC)
        lt = dev.latched[1]
        self.assertEqual(lt.energy, 400)
        self.assertEqual(lt.rule, "update")       # taken at the update
        self.assertGreaterEqual(lt.at, TICK)
        self.assertLess(lt.at, TICK + FEC)
        self.assertEqual(dev.latched[2].energy, 800)

    def test_rule2_only_while_a_session_is_open(self):
        hooks = Rec()
        dev = device(hooks, U=S)
        dev.transmit(TICK + S + 1)
        self.assertNotIn(1, dev.latched)              # no session: no latch
        hooks = Rec()
        dev = device(hooks, U=S)
        hooks.open = True
        dev.transmit(TICK + S - 1)                    # before B(1) + U
        self.assertNotIn(1, dev.latched)
        dev.transmit(TICK + S)
        self.assertEqual(dev.latched[1].rule, "transmit")
        self.assertEqual(dev.latched[1].energy, 0)

    def test_rule3_waits_for_the_covering_update(self):
        """A GET_STATEMENT accepted 0.1 s after B(1) with U = 0.25 s: the
        device waits for the covering update and latches exact energy; with
        no update, it latches at B(1) + min(U, 1 s) with the energy so far."""
        dev = device(U=FEC)
        dev.update(TICK - 1000, 100, TICK - 1000)     # [0, B(1) - 1000]
        rx(dev, get_statement(1), TICK + seconds(0.1))
        self.assertEqual(dev.transport.state(), "SENDING")
        self.assertNotIn(1, dev.latched)
        dev.update(TICK + seconds(0.2), 100, seconds(0.2) + 1000)
        self.assertEqual(dev.latched[1].rule, "update")
        self.assertEqual(dev.latched[1].energy, 200)
        st = pv.PlainStatement.decode(pv.join_object(
            object_frames(pump(dev, TICK + S, 20), pv.KIND_STATEMENT))[3])
        self.assertEqual(st.manifest.tick, 1)
        self.assertEqual(st.manifest.accumulator, 200)
        # No update: latched at the deadline, energy so far.
        dev2 = device(U=FEC)
        dev2.update(TICK - S, 100, TICK - S)          # 1 s at 100 W
        rx(dev2, get_statement(2), TICK + seconds(0.1))
        dev2.advance(TICK + FEC - 1)
        self.assertNotIn(1, dev2.latched)
        dev2.advance(TICK + FEC)
        self.assertEqual(dev2.latched[1].rule, "sign")
        self.assertEqual(dev2.latched[1].at, TICK + FEC)
        self.assertEqual(dev2.latched[1].energy, 100)
        # The wait never exceeds 1 s, whatever U.
        dev3 = device(U=2 * S)
        rx(dev3, get_statement(3), TICK)
        dev3.advance(TICK + S)
        self.assertEqual(dev3.latched[1].at, TICK + S)

    def test_rule4_settings_change_latches_first(self):
        """A gain change 0.5 s after B(1), before any update covered B(1):
        tick 1 is latched first with the old gain; the change bumps the
        epoch with first affected tick 2."""
        dev = device(U=S)
        dev.update(TICK - S, 150, TICK - S)
        dev.change(TICK + S // 2, left_gain=11000, field_status=(1, 2, 2, 0))
        lt1 = dev.latched[1]
        self.assertEqual(lt1.rule, "settings")
        self.assertEqual(lt1.settings.left_gain, pv.GAIN_UNITY)
        self.assertEqual(lt1.settings.epoch, 0)
        dev.update(2 * TICK + 10, 150, S)
        lt2 = dev.latched[2]
        self.assertEqual(lt2.settings.left_gain, 11000)
        self.assertEqual((lt2.settings.epoch,
                          lt2.settings.first_affected_tick), (1, 2))

    def test_one_event_crossing_several_boundaries_latches_each(self):
        dev = device(U=S)
        dev.update(5 * TICK + 7, 100, 5 * TICK + 7)   # 10 s at 100 W
        self.assertEqual([dev.latched[n].energy for n in range(1, 6)],
                         [200, 400, 600, 800, 1000])
        self.assertTrue(all(dev.latched[n].rule == "update"
                            for n in range(1, 6)))

    def test_statement_manifest_consistent_as_of_the_earlier_tick(self):
        """A settings change between two ticks, a statement signed before
        the next tick: the manifest is as of the earlier tick, old gain,
        old epoch, its energy."""
        dev = device(U=FEC)
        t = 0
        while t < TICK + FEC:
            t += FEC
            dev.update(t, 300, FEC)
        dev.change(TICK + S, left_gain=9000, field_status=(1, 2, 2, 0))
        rx(dev, get_statement(1), TICK + S + 10)
        st = pv.PlainStatement.decode(pv.join_object(object_frames(
            pump(dev, TICK + S + 20, 20), pv.KIND_STATEMENT))[3])
        self.assertEqual(st.manifest.tick, 1)
        self.assertEqual(st.manifest.accumulator, 600)
        self.assertEqual(st.manifest.settings.left_gain, pv.GAIN_UNITY)
        self.assertEqual(st.manifest.settings.epoch, 0)


def seconds(x):
    return model.seconds(x)


# ── The epoch, dev_norm and calibration age (12.1.5, 12.1.8) ────────────────


class TestEpoch(unittest.TestCase):
    def test_at_most_one_bump_per_boundary(self):
        dev = device(U=S)
        dev.change(S // 2, left_gain=10100, field_status=(1, 2, 2, 0))
        dev.change(S, reported_kind=1)
        dev.calibrate(S + 5, 3, over_air=True)
        st = dev.state
        self.assertEqual((st.epoch, st.first_affected_tick), (1, 1))
        dev.change(TICK + 5, left_gain=10200)
        self.assertEqual((st.epoch, st.first_affected_tick), (2, 2))

    def test_dev_norm_drift_under_threshold_accumulates(self):
        """Steps of 3 under a threshold of 8, measured from the reference:
        the epoch bumps when the total movement exceeds 8, not before."""
        dev = device(U=S, dev_norm=0, dev_norm_threshold=8)
        for i, v in enumerate((3, 6, 8)):
            dev.dev_norm(TICK * (i + 1) + 1, v)
            self.assertEqual(dev.state.epoch, 0, v)
        dev.dev_norm(TICK * 4 + 1, 9)
        self.assertEqual(dev.state.epoch, 1)
        self.assertEqual(dev.state.epoch_ref, 9)
        self.assertEqual(dev.state.first_affected_tick, 5)

    def test_minus_64_to_plus_64_bumps_and_sentinels_never_compute(self):
        dev = device(U=S, dev_norm=-64, dev_norm_threshold=100)
        dev.dev_norm(TICK + 1, 64)               # 128 > 100 in 16 bits
        self.assertEqual(dev.state.epoch, 1)
        dev.dev_norm(2 * TICK + 1, -128)         # unavailable: rule 4
        self.assertEqual(dev.state.epoch, 2)
        self.assertEqual(dev.state.epoch_ref, -128)
        dev.dev_norm(3 * TICK + 1, -128)         # still unavailable
        self.assertEqual(dev.state.epoch, 2)
        dev.dev_norm(4 * TICK + 1, 0)            # available again
        self.assertEqual(dev.state.epoch, 3)

    def test_dev_norm_beyond_limit_sets_vouch_bit_2(self):
        dev = device(U=S, dev_norm=60, dev_norm_threshold=20)
        dev.dev_norm(TICK + 1, 65)
        self.assertEqual(dev.state.vouch & 0x04, 0x04)
        self.assertEqual(dev.state.epoch, 1)
        dev.dev_norm(2 * TICK + 1, 63)
        self.assertEqual(dev.state.vouch & 0x04, 0)
        self.assertEqual(dev.state.epoch, 2)

    def test_calibration_age(self):
        """In this boot: ticks since it; before this boot: boots since it
        (bit 15); RAM only after a reboot: unavailable."""
        dev = device(U=S)
        self.assertEqual(dev.latched[0].settings.cal_age, 0x8003)
        dev.calibrate(TICK + 1, 2, over_air=False)
        dev.update(4 * TICK, 0, 0)
        self.assertEqual(dev.latched[4].settings.cal_age, 3)
        self.assertEqual(dev.latched[4].settings.cal_over_air, 0)
        st = gen.trainer_state(calibration=model.Calibration(
            boots_ago=1, persisted=False))
        self.assertEqual(st.calibration_age(0), pv.CAL_AGE_UNAVAILABLE)
        st = gen.trainer_state(calibration=model.Calibration(boots_ago=99999))
        self.assertEqual(st.calibration_age(0), 0x8000 | 0x7FFE)
        st = gen.trainer_state(calibration=model.Calibration(tick=0))
        self.assertEqual(st.calibration_age(0x9000), 0x7FFE)


# ── Statements (12.1.6, 12.1.11) ────────────────────────────────────────────


class TestStatements(unittest.TestCase):
    def test_counter_starts_at_one_and_failures_consume(self):
        dev = device()
        lt = dev.latched[0]
        self.assertEqual(dev.signer.sign_plain(lt, NONCE)
                         .manifest.statement_counter, 1)
        dev.signer.fail_next = 2
        self.assertEqual(dev.signer.sign_plain(lt, NONCE)
                         .manifest.statement_counter, 4)

    def test_subtypes_and_labels(self):
        dev = device()
        ident = dev.identity
        lt = dev.latched[0]
        plain = dev.signer.sign_plain(lt, NONCE)
        self.assertTrue(pv.verify(ident.certificate.public_key,
                                  plain.tbs(ident.cert_hash, ident.serving,
                                            NONCE), plain.signature))
        xy = pv.raw_of(gen.vector_key("verifier-ephemeral-0"))
        op, oh, keys = dev.signer.sign_open(lt, xy, CTX,
                                            gen.vector_key("device-ephemeral-0"),
                                            1, 2)
        tbs = op.tbs(ident.cert_hash, ident.serving, xy, CTX)
        self.assertEqual(oh, pv.statement_hash(tbs))
        self.assertEqual(keys.z, pv.ecdh_verifier(
            gen.vector_key("verifier-ephemeral-0"), op.device_eph_pub))
        # A negative state signs under the negative labels.
        neg = gen.trainer_state(vouch=1)
        dev2 = model.Device(gen.identity(), neg, update_period=FEC)
        p2 = dev2.signer.sign_plain(dev2.latched[0], NONCE)
        tbs2 = p2.tbs(ident.cert_hash, ident.serving, NONCE)
        self.assertEqual(tbs2[:32], pv.LABELS["label_stmt_neg"])
        tail = pv.CloseTail(1, 1234, 3, 3, 0, 0x08)
        dev.latch_crossed(10)
        close = dev.signer.sign_close(dev.state_manifest(10), 0, oh, tail)
        ctbs = close.tbs(ident.cert_hash, ident.serving, oh)
        self.assertEqual(ctbs[:32], pv.LABELS["label_close_neg"])
        self.assertEqual(ctbs[68:70], bytes([pv.STATEMENT_CLOSE,
                                             pv.OP_SESSION_CTL]))
        self.assertGreater(close.manifest.statement_counter,
                           op.manifest.statement_counter)

    def test_close_state_first_affected_tick_one_above(self):
        dev = device(U=S)
        dev.change(TICK + 5, left_gain=10050, field_status=(1, 2, 2, 0))
        dev.latch_crossed(TICK + 10, "close")
        m = dev.state_manifest(TICK + 10)
        self.assertEqual(m.tick, 1)
        self.assertEqual(m.settings.first_affected_tick, 2)

    def test_boot_check_refuses_a_mismatched_certificate(self):
        with self.assertRaises(ValueError):
            model.DeviceIdentity(gen.vector_key("treadmill-device"),
                                 gen.device_certificate(), gen.SERVING,
                                 gen.SIBLING, gen.FIRMWARE, 1)


# ── Transport (12.3.2 to 12.3.10) ───────────────────────────────────────────

CERT_FRAMES = 21
PLAIN_FRAMES = 20
OPEN_FRAMES = 26
CLOSE_FRAMES = 22


def cert_device(**kw):
    dev = device(**kw)
    rx(dev, get_cert(1), 0)
    out = pump(dev, 100, CERT_FRAMES)
    return dev, out


def close_object(dev, slot=0):
    """A signed close as the session layer would hand it over (opaque to
    the transport)."""
    lt = dev.latched[max(dev.latched)]
    tail = pv.CloseTail(slot, 99, 3, 3, 0, 0)
    return dev.signer.sign_close(lt, lt.energy, bytes(32), tail).encode()


class TestTransfer(unittest.TestCase):
    def test_probe_returns_the_certificate_then_holds(self):
        dev, out = cert_device()
        frames = object_frames(out, pv.KIND_CERT)
        self.assertEqual(len(frames), CERT_FRAMES)
        kind, toggle, sub, obj = pv.join_object(frames)
        self.assertEqual((kind, toggle, sub), (pv.KIND_CERT, 0, 0))
        self.assertEqual(obj, dev.identity.cert_bytes)
        self.assertEqual([f[1] & 0x1F for f in frames], list(range(21)))
        self.assertEqual(dev.transport.state(), "HOLDING")

    def test_toggle_shared_and_flipped_per_new_object(self):
        dev, out = cert_device()
        rx(dev, get_cert(2), 11 * S)                 # new object: toggle 1
        out = pump(dev, 11 * S + 10, CERT_FRAMES)
        self.assertEqual({(f[1] >> 5) & 1 for f in pages(out)}, {1})
        rx(dev, get_statement(3), 20 * S)            # kind 1 shares it: 0
        out = pump(dev, 20 * S + 10, PLAIN_FRAMES + 2)
        self.assertEqual({(f[1] >> 5) & 1 for f in pages(out)}, {0})

    def test_resend_resends_exactly_the_mask_in_order(self):
        dev, _ = cert_device()
        rx(dev, resend(2, pv.KIND_CERT, 0, (1 << 7) | (1 << 3) | (1 << 30)),
           10 * S)
        out = pump(dev, 10 * S + 10, 5)
        self.assertEqual([p[1] & 0x1F for p in pages(out)], [3, 7])
        self.assertEqual(pages(out)[0],
                         pv.split_object(0, 0, 0, dev.identity.cert_bytes)[3])

    def test_stale_resend_and_resend_of_dropped_object(self):
        dev, _ = cert_device()
        rx(dev, resend(2, pv.KIND_CERT, 1, 1), 10 * S)      # wrong toggle
        out = pump(dev, 10 * S + 10, 2)
        rx(dev, resend(3, pv.KIND_STATEMENT, 0, 1), 13 * S)  # wrong kind
        out += pump(dev, 13 * S + 10, 4)
        rx(dev, get_statement(4), 15 * S)            # pre-empts the cert
        rx(dev, resend(5, pv.KIND_CERT, 0, 1), 17 * S)
        out += pump(dev, 17 * S + 10, 30)
        st = statuses(out)
        self.assertIn((pv.STATUS_NOT_SUPPORTED, 0x32, pv.DETAIL_NOT_HELD), st)
        self.assertIn((pv.STATUS_NOT_SUPPORTED, 0x33, pv.DETAIL_NOT_HELD), st)
        self.assertIn((pv.STATUS_NOT_SUPPORTED, 0x35, pv.DETAIL_NOT_HELD),
                      st)                            # the cert was dropped

    def test_resend_cap_and_exact_repeat_counts_once(self):
        dev, _ = cert_device()
        t = 10 * S
        for tid in range(4):
            rx(dev, resend(tid + 2, pv.KIND_CERT, 0, 1), t)
            out = pump(dev, t + 10, 2)
            self.assertEqual(len(pages(out)), 1)
            t += 3 * S
        # An exact repeat of the second RESEND after its ignore window: no
        # new count (served, since it counted once already).
        t += S
        rx(dev, resend(3, pv.KIND_CERT, 0, 1), t)
        self.assertEqual(len(pages(pump(dev, t + 10, 2))), 1)
        t += 3 * S
        rx(dev, resend(9, pv.KIND_CERT, 0, 1), t)
        st = statuses(pump(dev, t + 10, 2))
        self.assertEqual(st, [(pv.STATUS_RATE_LIMITED, 0x39, 255)])

    def test_malformed_resends_are_not_counted(self):
        dev, _ = cert_device()
        t = 10 * S
        bad = [bytes([0x80, 1, 0, 0, 0]),            # kind 2
               bytes([0x08, 1, 0, 0, 0]),            # H with kind 0
               bytes([0x10, 1, 0, 0, 0]),            # slot bit with kind 0
               bytes([0x50, 1, 0, 0, 0]),            # kind 1, H 0, slot 1
               bytes([0x00, 0, 0, 0, 0]),            # empty mask
               bytes([0x01, 1, 0, 0, 0]),            # reserved bit 0
               bytes([0x00, 0, 0, 0, 0x80])]         # frame 31 only: empty
        for i, payload in enumerate(bad):
            rx(dev, pv.split_request(pv.OP_RESEND, i, payload), t)
            st = statuses(pump(dev, t + 10, 2))
            self.assertEqual(len(st), 1, i)
            self.assertEqual(st[0][0::2], (pv.STATUS_NOT_SUPPORTED,
                                           pv.DETAIL_MALFORMED), i)
            t += 3 * S
        for tid in range(10, 14):                    # four still served
            rx(dev, resend(tid, pv.KIND_CERT, 0, 2), t)
            self.assertEqual(len(pages(pump(dev, t + 10, 2))), 1)
            t += 3 * S

    def test_interleaved_requesters_get_busy(self):
        dev = device()
        st_frames = get_statement(2)
        op_frames = open_session(3)
        dev.receive(st_frames[0], 0)
        dev.receive(op_frames[0], 10)                # another (op, tid)
        dev.receive(st_frames[0], 20)                # duplicate: accepted
        for f in st_frames[1:]:
            dev.receive(f, 30)
        out = pump(dev, 100, PLAIN_FRAMES + 3)
        self.assertEqual(statuses(out), [(pv.STATUS_BUSY, 0x43, 0)])
        self.assertEqual(len(object_frames(out, pv.KIND_STATEMENT)),
                         PLAIN_FRAMES)

    def test_partial_request_times_out_and_frees_the_buffer(self):
        dev = device()
        a = get_statement(2)
        dev.receive(a[0], 0)
        dev.receive(a[1], 9 * S)                     # does not restart it
        b = get_statement(3)
        dev.receive(b[0], 10 * S - 1)                # still open: BUSY
        for f in b:
            dev.receive(f, 10 * S)                   # timed out: accepted
        out = pump(dev, 10 * S + 10, PLAIN_FRAMES + 2)
        self.assertEqual(statuses(out), [(pv.STATUS_BUSY, 0x23, 0)])
        self.assertEqual(len(object_frames(out, pv.KIND_STATEMENT)),
                         PLAIN_FRAMES)
        # A late frame of the dropped request creates nothing.
        dev.receive(a[3], 16 * S)
        self.assertIsNone(dev.transport.reassembly)

    def test_late_repeat_of_the_final_frame_creates_nothing(self):
        dev = device()
        f = get_statement(2)
        rx(dev, f, 0)
        pump(dev, 10, PLAIN_FRAMES)
        rx(dev, f, 9 * S)                            # whole request again
        self.assertEqual(dev.transport.state(), "HOLDING")
        self.assertEqual(dev.signer.counter, 1)
        rx(dev, f[3:], 10 * S + 5)                   # after the window
        self.assertIsNone(dev.transport.reassembly)
        self.assertEqual(dev.signer.counter, 1)

    def test_new_request_preempts_holding_refused_does_not(self):
        dev, _ = cert_device()
        rx(dev, [bytes([0xF6, 0x00, 0x71, 0, 0, 0, 0, 1])], 10 * S)  # 1 bad
        self.assertIsNotNone(dev.transport.shared)
        rx(dev, get_statement(4), 12 * S)
        self.assertIsNone(dev.transport.shared)      # pre-empted at once
        dev.advance(13 * S)                          # rule 3's wait ends
        self.assertEqual(dev.transport.shared.kind, pv.KIND_STATEMENT)

    def test_busy_while_sending_leaves_the_object(self):
        dev = device()
        rx(dev, get_cert(1), 0)
        pump(dev, 10, 5)
        rx(dev, get_cert(2), 2 * S)
        out = pump(dev, 2 * S + 10, CERT_FRAMES)
        st = statuses(out)
        self.assertEqual(st, [(pv.STATUS_BUSY, 0x12, 0)])
        self.assertEqual(len(object_frames(out, pv.KIND_CERT)),
                         CERT_FRAMES - 5)

    def test_unknown_ops_and_malformed_requests(self):
        cases = [(bytes([0xF6, 0x00, 0x01, 0, 0, 0, 0, 0]),
                  (pv.STATUS_NOT_SUPPORTED, 0x01, 0)),     # op 0
                 (bytes([0xF6, 0x00, 0x71, 0, 0, 0, 0, 0]),
                  (pv.STATUS_NOT_SUPPORTED, 0x71, 0)),     # op 7
                 (bytes([0xF6, 0x00, 0x11, 0, 0, 0, 0, 1]),
                  (pv.STATUS_NOT_SUPPORTED, 0x11, 1)),     # reserved byte
                 (bytes([0xF6, 0x01, 0x11, 0, 0, 0, 0, 0]),
                  (pv.STATUS_NOT_SUPPORTED, 0x11, 1)),     # count 2
                 (bytes([0xF6, 0x43, 0x21, 0, 0, 0, 0, 0]),
                  (pv.STATUS_NOT_SUPPORTED, 0x21, 1))]     # index 4 of 4
        for frame, want in cases:
            dev = device()
            dev.receive(frame, 0)
            out = pump(dev, 10, 3)
            self.assertEqual(statuses(out), [want], frame.hex())
            self.assertIsNone(dev.transport.shared)
            self.assertEqual(dev.transport.state(), "IDLE")

    def test_request_frame_bucket(self):
        dev = device()
        for _ in range(16):                          # stray index 1 of 4
            dev.receive(bytes([0xF6, 0x13, 0x21, 0, 0, 0, 0, 0]), 0)
        dev.receive(get_cert(5)[0], 0)               # 17th frame: ignored
        self.assertIsNone(dev.transport.shared)
        dev.receive(get_cert(5)[0], S // 8)          # one token back
        self.assertIsNotNone(dev.transport.shared)

    def test_status_limit_one_per_two_seconds(self):
        dev = device()
        dev.receive(bytes([0xF6, 0x00, 0x01, 0, 0, 0, 0, 0]), 0)
        st = statuses(pump(dev, 10, 1))
        dev.receive(bytes([0xF6, 0x00, 0x02, 0, 0, 0, 0, 0]), S)
        dev.receive(bytes([0xF6, 0x00, 0x03, 0, 0, 0, 0, 0]), 2 * S)
        st += statuses(pump(dev, 2 * S + 10, 4))
        self.assertEqual([x[1] for x in st], [0x01, 0x03])
        # One status buffer: a status decided before the last one was sent
        # replaces it.
        dev.receive(bytes([0xF6, 0x00, 0x04, 0, 0, 0, 0, 0]), 5 * S)
        dev.receive(bytes([0xF6, 0x00, 0x05, 0, 0, 0, 0, 0]), 7 * S)
        st = statuses(pump(dev, 7 * S + 10, 3))
        self.assertEqual([x[1] for x in st], [0x05])

    def test_signature_window(self):
        dev = device()
        rx(dev, get_statement(1), 0)
        pump(dev, 10, PLAIN_FRAMES)                  # 20 x 0.25 s = 5 s
        rx(dev, get_statement(2), 6 * S)
        st = statuses(pump(dev, 6 * S + 10, 2))
        self.assertEqual(st, [(pv.STATUS_RATE_LIMITED, 0x22, 4)])
        rx(dev, get_statement(3), 10 * S)
        dev.advance(11 * S)
        self.assertEqual(dev.transport.shared.toggle, 1)

    def test_get_cert_repeat_during_holding_is_ignored(self):
        dev, _ = cert_device()
        rx(dev, get_cert(1), 20 * S)                 # same tid and payload
        self.assertEqual(dev.transport.shared.toggle, 0)
        self.assertEqual(dev.transport.state(), "HOLDING")
        rx(dev, get_cert(2), 21 * S)                 # another tid: new one
        self.assertEqual(dev.transport.shared.toggle, 1)

    def test_hold_ends_thirty_seconds_after_last_frame_capped(self):
        dev, out = cert_device()
        last = out[-1][0]
        dev.advance(last + 20 * S)
        self.assertEqual(dev.transport.state(), "HOLDING")
        rx(dev, resend(2, 0, 0, 1), last + 20 * S)
        out = pump(dev, last + 20 * S + 10, 1)       # restarts the hold
        dev.advance(out[0][0] + 30 * S - 1)
        self.assertEqual(dev.transport.state(), "HOLDING")
        dev.advance(out[0][0] + 30 * S)
        self.assertEqual(dev.transport.state(), "IDLE")
        # A RESEND accepted but not emitted before the hold ends restarts
        # nothing: the hold runs from the last EMITTED frame.
        dev, out = cert_device()
        last = out[-1][0]
        rx(dev, resend(2, 0, 0, 1), last + 30 * S - 1)
        self.assertEqual(pages(pump(dev, last + 30 * S, 1)), [])
        self.assertEqual(dev.transport.state(), "IDLE")
        # The hard cap: 5 min from the first frame, whatever the RESENDs.
        params = model.ModelParams(resend_cap=100)
        dev, out = cert_device(params=params)
        first = out[0][0]
        t, tid = out[-1][0] + 20 * S, 2
        while t < first + 300 * S:
            rx(dev, resend(tid % 16, 0, 0, 1), t)
            pump(dev, t + 1, 1)
            t += 20 * S
            tid += 1
        dev.advance(first + 300 * S)
        self.assertEqual(dev.transport.state(), "IDLE")

    def test_refused_write_stays_pending(self):
        dev = device()
        rx(dev, get_cert(1), 0)
        out = pump(dev, 10, 3, ok=False)
        self.assertEqual([p[1] & 0x1F for p in pages(out)], [0, 0, 0])
        out = pump(dev, S, 2)
        self.assertEqual([p[1] & 0x1F for p in pages(out)], [0, 1])


class TestSessionsOnTheTransport(unittest.TestCase):
    """The transport's side of opens and closes; the session layer is a
    test double (package 4b-device writes the real one)."""

    def open_device(self, slot=0, t_code=3):
        hooks = Rec()
        hooks.admissions.append((slot, t_code))
        dev = device(hooks)
        rx(dev, open_session(1, 0, t_code), 0)
        return dev, hooks

    def test_open_refused_slots_full_without_session_layer(self):
        dev = device()
        rx(dev, open_session(1), 0)
        self.assertEqual(statuses(pump(dev, 10, 2)),
                         [(pv.STATUS_SLOTS_FULL, 0x41, 0)])
        self.assertIsNone(dev.transport.last_open)   # no ECDH: no window

    def test_off_curve_verifier_key_refused_before_any_work(self):
        dev = device()
        bad = bytes(64)
        rx(dev, pv.split_request(pv.OP_OPEN_SESSION, 1,
                                 bad + bytes([3]) + CTX), 0)
        self.assertEqual(statuses(pump(dev, 10, 2)),
                         [(pv.STATUS_NOT_SUPPORTED, 0x41, 1)])
        self.assertIsNone(dev.transport.last_open)
        self.assertEqual(dev.signer.counter, 0)

    def test_opening_statement_held_per_slot_and_h_bit(self):
        dev, hooks = self.open_device(slot=1)
        opened = [c for c in hooks.calls if c[0] == "opened"]
        self.assertEqual(len(opened), 1)
        st = opened[0][2]
        out = pump(dev, 10, OPEN_FRAMES)
        frames = object_frames(out, pv.KIND_STATEMENT)
        self.assertEqual(pv.join_object(frames)[3], st.encode())
        self.assertEqual(hooks.calls[-1][:2], ("first_pass_done", 1))
        # Another request does not evict it; H = 1 serves it by slot.
        rx(dev, get_cert(2), 8 * S)
        pump(dev, 8 * S + 10, CERT_FRAMES)
        rx(dev, resend(3, pv.KIND_STATEMENT, 0, 1 << 25, slot=1, h=1),
           15 * S)
        out = pump(dev, 15 * S + 10, 2)
        self.assertEqual(pages(out), [frames[25]])
        # H = 1 for the other slot, or H = 0, does not reach it.
        rx(dev, resend(4, pv.KIND_STATEMENT, 0, 1, slot=0, h=1), 18 * S)
        st_ = statuses(pump(dev, 18 * S + 10, 1))
        rx(dev, resend(5, pv.KIND_STATEMENT, 0, 1), 21 * S)
        self.assertEqual(st_ + statuses(pump(dev, 21 * S + 10, 3)),
                         [(pv.STATUS_NOT_SUPPORTED, 0x34, pv.DETAIL_NOT_HELD),
                          (pv.STATUS_NOT_SUPPORTED, 0x35,
                           pv.DETAIL_NOT_HELD)])

    def test_open_window_and_signature_window(self):
        dev, hooks = self.open_device(slot=0)
        pump(dev, 10, OPEN_FRAMES)
        hooks.admissions.append((1, 3))
        rx(dev, open_session(2, 1), 12 * S)
        st = statuses(pump(dev, 12 * S + 10, 2))
        self.assertEqual(st, [(pv.STATUS_RATE_LIMITED, 0x42, 18)])
        rx(dev, open_session(3, 1), 30 * S)
        dev.advance(31 * S)
        self.assertIsNotNone(dev.transport.opens[1])

    def test_no_checkpoint_before_the_start_notice(self):
        """No checkpoint during the opening statement's first pass (refused
        when posted), and none before the start notice's first copy
        (12.3.6, P15)."""
        dev, hooks = self.open_device(slot=0)
        ck = bytes([0xF5, 0x01, 0, 0, 1, 2, 3, 4])
        self.assertFalse(dev.transport.queue_checkpoint(0, ck, 5))
        out = pump(dev, 10, OPEN_FRAMES)
        self.assertNotIn(ck, pages(out))
        self.assertTrue(dev.transport.queue_checkpoint(0, ck, 7 * S))
        start = bytes([0xF5, 0x90, 0, 0, 9, 9, 9, 9])
        dev.transport.queue_notice(0, "start", start, 7 * S)
        out = pump(dev, 7 * S, 6)
        self.assertEqual(pages(out)[:2], [start, ck])

    def test_close_preempts_and_the_suspended_object_resumes(self):
        dev = device()
        rx(dev, get_cert(1), 0)
        first = pump(dev, 10, 5)
        dev.transport.submit_close(0, close_object(dev), 2 * S)
        rx(dev, get_statement(2), 2 * S + 1)         # suspended: still BUSY
        out = pump(dev, 2 * S + 10, CLOSE_FRAMES + CERT_FRAMES - 5 + 2)
        kinds = [(p[1] >> 6, p[1] & 0x1F) for p in pages(out)]
        self.assertEqual(kinds[:CLOSE_FRAMES],
                         [(pv.KIND_CLOSE, i) for i in range(CLOSE_FRAMES)])
        self.assertEqual(kinds[CLOSE_FRAMES], (pv.KIND_STATUS, 0))
        self.assertEqual(kinds[1 + CLOSE_FRAMES:],
                         [(pv.KIND_CERT, i) for i in range(5, CERT_FRAMES)])
        self.assertEqual(len(pages(first)), 5)

    def test_held_close_resend_outside_the_cap_and_after_a_probe(self):
        dev = device()
        obj = close_object(dev, slot=1)
        dev.transport.submit_close(1, obj, 0)
        frames = object_frames(pump(dev, 10, CLOSE_FRAMES), pv.KIND_CLOSE)
        self.assertEqual(pv.join_object(frames)[3], obj)
        rx(dev, get_cert(1), 7 * S)                  # a probe meanwhile
        pump(dev, 7 * S + 10, CERT_FRAMES)
        t = 20 * S
        for tid in range(2, 9):                      # seven: no cap
            rx(dev, resend(tid, pv.KIND_CLOSE, 0, 1 << 21, slot=1), t)
            self.assertEqual(pages(pump(dev, t + 10, 1)), [frames[21]])
            t += 3 * S
        # A statement with the same toggle never answers a close RESEND,
        # and a close RESEND for the other slot gets detail 2.
        rx(dev, resend(9, pv.KIND_CLOSE, 0, 1, slot=0), t)
        self.assertEqual(statuses(pump(dev, t + 10, 1)),
                         [(pv.STATUS_NOT_SUPPORTED, 0x39, 2)])

    def test_two_slots_closes_queue_and_resend_their_own(self):
        dev = device()
        a, b = close_object(dev, 0), close_object(dev, 1)
        dev.transport.submit_close(0, a, 0)
        pump(dev, 10, 3)
        dev.transport.submit_close(1, b, S)
        out = pump(dev, S + 10, 2 * CLOSE_FRAMES)
        got = object_frames(out, pv.KIND_CLOSE)
        ta = dev.transport.closes[0].toggle
        tb = dev.transport.closes[1].toggle
        self.assertNotEqual(ta, tb)
        self.assertEqual([(f[1] >> 5) & 1 for f in got[:CLOSE_FRAMES - 3]],
                         [ta] * (CLOSE_FRAMES - 3))
        self.assertEqual([(f[1] >> 5) & 1 for f in got[CLOSE_FRAMES - 3:]],
                         [tb] * CLOSE_FRAMES)
        t = 20 * S
        for slot, obj, tog in ((0, a, ta), (1, b, tb)):
            rx(dev, resend(slot + 2, pv.KIND_CLOSE, tog, (1 << 22) - 1,
                           slot=slot), t)
            again = object_frames(pump(dev, t + 10, CLOSE_FRAMES),
                                  pv.KIND_CLOSE)
            self.assertEqual(pv.join_object(again)[3], obj)
            t += 10 * S

    def test_close_hold_five_minutes_then_release(self):
        hooks = Rec()
        dev = device(hooks)
        dev.transport.submit_close(0, close_object(dev), 0)
        pump(dev, 10, CLOSE_FRAMES)
        self.assertTrue(dev.transport.slot_busy(0))
        dev.advance(300 * S - 1)
        self.assertTrue(dev.transport.slot_busy(0))
        dev.advance(300 * S)
        self.assertFalse(dev.transport.slot_busy(0))
        self.assertEqual(hooks.calls[-1], ("close_expired", 0, 300 * S))
        dev2 = device()
        dev2.transport.submit_close(1, close_object(dev2, 1), 0)
        dev2.transport.release_slot(1, 5 * S)
        self.assertFalse(dev2.transport.slot_busy(1))


def session_device(slots, hooks=None):
    """A device with a session open in each of `slots` (first pass done,
    start notice sent), and the count at which it is ready."""
    hooks = hooks or Rec()
    dev = device(hooks)
    t = 0
    for i, slot in enumerate(slots):
        hooks.admissions.append((slot, 3))
        rx(dev, open_session(1 + i, i), t)
        pump(dev, t + 10, OPEN_FRAMES)
        dev.transport.queue_notice(slot, "start", bytes(
            [0xF5, 0x90 | (slot << 6), 0, 0, 7, 7, 7, slot]), t + 8 * S)
        pump(dev, t + 8 * S, 4)
        t += 31 * S
    return dev, hooks, t


class TestRanking(unittest.TestCase):
    def test_share_order(self):
        """12.3.8: first-time echoes and finals, other first-time notices,
        a close's object frames, status frames, held opening statements'
        frames, the shared object's frames, re-sent replies last."""
        hooks = Rec()
        hooks.admissions.append((1, 3))
        dev = device(hooks)
        rx(dev, open_session(1), 0)                  # held open, slot 1
        tr = dev.transport
        tr.submit_close(0, close_object(dev), 1)
        # (the open's 16 frames emptied the bucket; one token is back)
        dev.receive(bytes([0xF6, 0x00, 0x01, 0, 0, 0, 0, 0]), S // 8)
        dup = bytes([0xF5, 0xA0, 1, 1, 1, 1, 1, 1])
        tr.queue_duplicate_reply(0, [dup], S // 8)
        echo = bytes([0xF5, 0xA0, 0, 0, 0, 0, 0, 1])
        state = bytes([0xF5, 0x80, 0, 0, 0, 0, 0, 2])
        tr.queue_notice(0, "state", state, S // 8)
        tr.queue_notice(0, "echo", echo, S // 8)
        out = pages(pump(dev, S, 4 + 3 + CLOSE_FRAMES + 1 + OPEN_FRAMES + 1))
        self.assertEqual(out[:3], [echo] * 3)
        self.assertEqual(out[3:7], [state] * 4)
        k = [(p[1] >> 6) for p in out[7:7 + CLOSE_FRAMES]]
        self.assertEqual(k, [pv.KIND_CLOSE] * CLOSE_FRAMES)
        self.assertEqual(out[7 + CLOSE_FRAMES][1] >> 6, pv.KIND_STATUS)
        k = [(p[1] >> 6) for p in out[8 + CLOSE_FRAMES:8 + CLOSE_FRAMES
                                      + OPEN_FRAMES]]
        self.assertEqual(k, [pv.KIND_STATEMENT] * OPEN_FRAMES)
        self.assertEqual(out[-1], dup)

    def test_one_slot_in_three_for_a_pending_transfer(self):
        """Checkpoints first, but a pending transfer frame gets at least
        one provenance slot in three; an unsent checkpoint is replaced by
        the slot's next one."""
        dev, hooks, t = session_device((0,))
        rx(dev, get_cert(9), t)
        tr = dev.transport
        seq = []
        for i in range(9):
            ck = bytes([0xF5, i, 0, 0, 0, 0, 0, i])
            tr.queue_checkpoint(0, ck, t + i * FEC)
            page = dev.claim(t + i * FEC + 1)
            dev.sent(True, t + i * FEC + 1)
            seq.append("C" if page[0] == 0xF5 else "T")
        self.assertEqual("".join(seq), "CCTCCTCCT")
        t += 100 * S
        tr.queue_checkpoint(0, bytes([0xF5]) + bytes(7), t)
        tr.queue_checkpoint(0, bytes([0xF5, 1]) + bytes(6), t)
        self.assertEqual(dev.claim(t + 1), bytes([0xF5, 1]) + bytes(6))
        dev.sent(True, t + 1)

    def test_older_checkpoint_first_across_slots(self):
        dev, hooks, t = session_device((0, 1))
        tr = dev.transport
        tr.queue_checkpoint(1, bytes([0xF5, 0x41]) + bytes(6), t)
        tr.queue_checkpoint(0, bytes([0xF5, 0x01]) + bytes(6), t)
        out = pages(pump(dev, t + 10, 2))
        self.assertEqual([p[1] for p in out], [0x41, 0x01])


class TestLimiters(unittest.TestCase):
    def test_keepalive_limit_per_slot(self):
        dev = device()
        tr = dev.transport
        got = [tr.keepalive_allowed(0, i * 100) for i in range(5)]
        self.assertEqual(got, [True] * 4 + [False])
        self.assertTrue(tr.keepalive_allowed(1, 500))   # per slot
        self.assertTrue(tr.keepalive_allowed(0, S + 1))
        self.assertEqual(tr.keepalive_dropped[0], 1)

    def test_duplicate_reply_limit(self):
        dev = device()
        tr = dev.transport
        self.assertTrue(tr.queue_duplicate_reply(0, [bytes(8)], 0))
        self.assertFalse(tr.queue_duplicate_reply(0, [bytes(8)], 4 * S - 1))
        self.assertTrue(tr.queue_duplicate_reply(1, [bytes(8)], 1))
        self.assertTrue(tr.queue_duplicate_reply(0, [bytes(8)], 4 * S))

    def test_session_ctl_exempt_spare_dropped(self):
        """SESSION_CTL reaches the session layer under a full bucket and
        with a recycled transfer id; sub-op 3 never does."""
        hooks = Rec()
        hooks.states[0] = "open"
        dev = device(hooks)
        for _ in range(16):
            dev.receive(bytes([0xF6, 0x13, 0x21, 0, 0, 0, 0, 0]), 0)
        ka = pv.SessionCtl(0, 0, 0, 1, bytes(4)).payload()
        f = pv.split_request(pv.OP_SESSION_CTL, 4, ka)[0]
        dev.receive(f, 1)
        dev.receive(f, 2)                            # same tid: delivered
        spare = bytes([0x60, 0, 0, 0, 0])            # sub-op 3
        dev.receive(pv.split_request(pv.OP_SESSION_CTL, 5, spare)[0], 3)
        ctls = [c for c in hooks.calls if c[0] == "ctl"]
        self.assertEqual(len(ctls), 2)
        self.assertEqual(statuses(pump(dev, 10, 2)), [])


# ── FE-C (12.3.11) and Bicycle Power (12.3.12) schedules ────────────────────


class TestFecSchedule(unittest.TestCase):
    def test_case23_every_position_gap_is_five_messages(self):
        """Case 23: an 800 W to 250 W step at each of the five positions,
        1 Hz commands, provenance pending throughout, no loss: the longest
        page-25 gap is 5 messages (1.25 s) and the new power is on the air
        within it."""
        for pos in range(5):
            r = model.fec_case23(100 + pos)
            self.assertEqual(r["longest_gap_messages"], 5, pos)
            self.assertEqual(r["longest_gap_s"], 1.25)
            self.assertLessEqual(r["step_latency_messages"], 5)
            self.assertTrue(all(w == 250 for m, w in r["page25"]
                                if m >= 100 + pos))

    def test_f1_f2_idle_is_the_provenance_off_schedule(self):
        on = model.FecSchedule()
        rows = []
        for m in range(264):
            if m % 7 == 0:
                on.command()
            rows.append(on.next(False)["page"])
        # Provenance off: slot 3 is page 71 when pending, else page 25.
        off, pending = [], False
        for m in range(264):
            if m % 7 == 0:
                pending = True
            g, s = divmod(m, 5)
            common = g % 13 == 12
            page = [16, 16, 25, 25, 17][s]
            if common and s in (3, 4):
                page = 80 if s == 3 else 81
            elif s == 3 and pending:
                page, pending = 71, False
            off.append(page)
        self.assertEqual(rows, off)

    def test_f4_page71_bound_under_zwift_rate_commands(self):
        """A command every 1.3 s (5.2 messages): page 71 never waits more
        than 14 messages, 19 across a common-page group; provenance gets at
        least one of every three available slots 3 (F5)."""
        fec = model.FecSchedule()
        rows, pend, waits, last_cmd = [], None, [], -10
        for m in range(4000):
            t = m * 0.25
            if t - last_cmd >= 1.3 - 1e-9:
                fec.command()
                last_cmd = t
                if pend is None:
                    pend = m
            r = fec.next(True)
            rows.append(r)
            if r["page"] == 71:
                waits.append((m - pend, pend))
                pend = None
        for w, since in waits:
            common_between = any(r["slot"] == 3 and (r["group"] % 13 == 12)
                                 for r in rows[since:since + w + 1])
            self.assertLessEqual(w, 19 if common_between else 14)
        avail = [r for r in rows if r["cls"] is not None or
                 (r["slot"] == 3 and r["group"] % 13 != 12)]
        for i in range(len(avail) - 2):
            self.assertIn(model.CLASS_PROV,
                          [a["cls"] for a in avail[i:i + 3]])

    def test_f3_refused_counts_as_taken_and_stays_pending(self):
        fec = model.FecSchedule()
        for _ in range(3):
            fec.next(True)
        r = fec.next(True, write_ok=False)
        self.assertEqual((r["slot"], r["cls"], r["page"], r["on_air"]),
                         (3, model.CLASS_PROV, model.PROV_PAGE, 25))
        self.assertFalse(r["prov_sent"])
        fec.command()
        for _ in range(5):
            r = fec.next(True)
        self.assertEqual(r["page"], 71)              # the turn moved on


class TestPowerSchedule(unittest.TestCase):
    def test_c1_c2_saturated(self):
        ps = model.PowerSchedule()
        rows = [ps.next(True) for _ in range(121 * 90)]
        prov = [r["slot"] for r in rows if r["page"] == model.PROV_PAGE]
        self.assertTrue(all(b - a >= 4 for a, b in zip(prov, prov[1:])))
        self.assertFalse(any(r["m"] in (117, 118, 0, 1) for r in rows
                             if r["page"] == model.PROV_PAGE))
        self.assertEqual(max(model.power_page_gaps(rows)), 3)
        for c in range(1, 89):
            n = sum(1 for r in rows[c * 121:(c + 1) * 121]
                    if r["page"] == model.PROV_PAGE)
            self.assertEqual(n, 29)
        for i in range(len(rows) - 3):
            self.assertGreaterEqual(sum(1 for r in rows[i:i + 4]
                                        if r["page"] == 0x10), 2)

    def test_page82_and_calibration_exchange(self):
        ps = model.PowerSchedule(page82=(60, 181), cal_requests=(300, 320),
                                 cal_responses=(303,))
        rows = [ps.next(True) for _ in range(400)]
        prov = [r["slot"] for r in rows if r["page"] == model.PROV_PAGE]
        self.assertFalse([s for s in prov if abs(s - 60) <= 3
                          or abs(s - 181) <= 3])
        self.assertFalse([s for s in prov if 301 <= s <= 306])
        self.assertEqual(rows[303]["page"], 1)
        # 320 is within 41 slots of 300's start: it opens no exchange.
        self.assertEqual(ps.exchanges, [(301, 306)])

    def test_refused_repeat_counts_for_c1(self):
        ps = model.PowerSchedule()
        for _ in range(2):                           # m = 0, 1: C2
            self.assertEqual(ps.next(True)["page"], 0x10)
        r = ps.next(True)
        self.assertEqual(r["page"], model.PROV_PAGE)
        r2 = ps.next(False, write_ok=False, prev_on_air=model.PROV_PAGE)
        self.assertEqual(r2["on_air"], model.PROV_PAGE)
        nxt = [ps.next(True)["page"] for _ in range(4)]
        self.assertEqual(nxt.index(model.PROV_PAGE), 3)   # slot 3 + 4 = 7


class TestMoreRules(unittest.TestCase):
    def test_each_settings_field_changed_signed_reported_flagged(self):
        """Every settings field, vouch and source: the change bumps the
        epoch (rule 1), is latched at the next boundary, and a statement
        after it reports the new value."""
        changes = [("reported_kind", {"reported_kind": 2}),
                   ("left_gain", {"left_gain": 9900,
                                  "field_status": (1, 2, 2, 0)}),
                   ("right_gain", {"right_gain": 10100,
                                   "field_status": (0, 1, 2, 0)}),
                   ("crank_length", {"crank_length": 130,
                                     "field_status": (0, 2, 1, 0)}),
                   ("auto_zero_on", {"auto_zero_on": 0}),
                   ("dev_norm_threshold", {"dev_norm_threshold": 12}),
                   ("vouch", {"vouch": 0x10}),
                   ("source", {"source": 2})]
        for name, fields in changes:
            dev = device(U=S)
            dev.change(TICK + 1, **fields)
            dev.update(2 * TICK, 100, 2 * TICK)
            lt = dev.latched[2]
            self.assertEqual((lt.settings.epoch,
                              lt.settings.first_affected_tick), (1, 2), name)
            rx(dev, get_statement(1), 2 * TICK + 10)
            st = pv.PlainStatement.decode(pv.join_object(object_frames(
                pump(dev, 2 * TICK + 20, 20), pv.KIND_STATEMENT))[3])
            m = st.manifest
            for k, v in fields.items():
                if k in ("vouch", "source"):
                    self.assertEqual(getattr(m, k), v, name)
                else:
                    got = getattr(m.settings, k)
                    self.assertEqual(got, tuple(v) if isinstance(v, tuple)
                                     else v, name)
            self.assertEqual(m.settings.epoch, 1, name)

    def test_close_frames_reach_the_session_layer_in_every_state(self):
        """A SESSION_CTL close while a certificate is being sent, while a
        half-sent OPEN_SESSION holds the reassembly buffer, and 5 s after a
        statement signature: delivered each time, never BUSY."""
        hooks = Rec()
        hooks.states[0] = "open"
        dev = device(hooks)
        close = pv.split_request(pv.OP_SESSION_CTL, 6, pv.SessionCtl(
            0, pv.SUBOP_CLOSE, 0, 1, bytes(4)).payload())[0]
        rx(dev, get_cert(1), 0)
        pump(dev, 10, 3)
        dev.receive(close, S)
        dev.receive(open_session(2)[0], 2 * S)
        dev.receive(close, 2 * S + 1)
        pump(dev, 3 * S, 30)
        rx(dev, get_statement(3), 20 * S)
        pump(dev, 20 * S + 10, 20)
        dev.receive(close, 25 * S)
        self.assertEqual(len([c for c in hooks.calls if c[0] == "ctl"]), 3)
        st = statuses(pump(dev, 26 * S, 3))
        self.assertNotIn(pv.STATUS_BUSY, [x[0] for x in st])

    def test_tick_and_device_time_share_bits(self):
        """Bits 7..31 of every device time equal the low 25 bits of the tick
        at that instant, across the 32-bit wrap of device time."""
        wrap = (1 << 32) * model.C64_DIV
        for at in (0, 1, TICK - 1, TICK, 12345678901, wrap - 1, wrap,
                   wrap + 3 * TICK + 77, 3 * wrap + 5):
            dt, tk = model.device_time(at), model.tick_of(at)
            self.assertEqual(dt >> 7, tk & ((1 << 25) - 1), at)
        self.assertEqual(model.boundary(3), 3 * TICK)
        self.assertEqual(model.tick_of(model.boundary(3)), 3)


class TestCarriageReadings(unittest.TestCase):
    """The readings P1 to P15 take (tools/vectors/provenance/set1/
    README.md), each one asserted."""

    def test_p1_resend_never_busy_merges_into_the_pass(self):
        dev = device()
        rx(dev, get_cert(1), 0)
        out = pump(dev, 10, 5)                        # frames 0..4 sent
        rx(dev, resend(2, pv.KIND_CERT, 0, (1 << 1) | (1 << 9)), 2 * S)
        out = pump(dev, 2 * S + 10, 18)
        # R45: frame 9 (not yet sent) is ignored, frame 1 (sent) queues
        # behind the first pass; no BUSY.
        self.assertEqual([p[1] & 0x1F for p in pages(out)],
                         list(range(5, 21)) + [1])
        self.assertEqual(statuses(out), [])

    def test_p1_exact_repeat_of_the_last_resend_is_ignored(self):
        dev, _ = cert_device()
        rx(dev, resend(2, pv.KIND_CERT, 0, 1), 10 * S)
        self.assertEqual(len(pages(pump(dev, 10 * S + 10, 2))), 1)
        rx(dev, resend(2, pv.KIND_CERT, 0, 1), 12 * S)      # lost ACK
        self.assertEqual(pages(pump(dev, 12 * S + 10, 2)), [])
        self.assertEqual(dev.transport.shared.resends, 1)

    def test_p2_busy_during_a_close_first_pass_and_signing(self):
        dev = device()
        dev.transport.close_accepted(0, 0)
        rx(dev, get_cert(1), 1)
        self.assertEqual(statuses(pump(dev, 10, 1)),
                         [(pv.STATUS_BUSY, 0x11, 0)])
        dev.transport.submit_close(0, close_object(dev), S)
        rx(dev, get_cert(2), 3 * S)
        pump(dev, 3 * S + 10, CLOSE_FRAMES)
        rx(dev, get_cert(3), 10 * S)                  # first pass over
        self.assertEqual(dev.transport.shared.kind, pv.KIND_CERT)

    def test_p4_slots_full_before_the_windows(self):
        hooks = Rec()
        dev = device(hooks)
        rx(dev, get_statement(1), 0)
        pump(dev, 10, PLAIN_FRAMES)
        rx(dev, open_session(2), 6 * S)               # nothing admitted
        self.assertEqual(statuses(pump(dev, 6 * S + 10, 1)),
                         [(pv.STATUS_SLOTS_FULL, 0x42, 0)])
        hooks.admissions.append((0, 3))
        rx(dev, open_session(3), 8 * S)               # admitted: window
        self.assertEqual(statuses(pump(dev, 8 * S + 10, 1)),
                         [(pv.STATUS_RATE_LIMITED, 0x43, 2)])
        self.assertEqual(hooks.admissions, [(0, 3)])  # admit is a query

    def test_p3_p10_ignore_list_is_for_multi_frame_requests(self):
        dev, _ = cert_device()
        dev.transport.shared = None                   # dropped
        rx(dev, get_cert(1), 6 * S)                   # same tid, < 10 s
        self.assertIsNotNone(dev.transport.shared)
        dev = device()
        f = get_statement(3)
        rx(dev, f, 0)
        pump(dev, 10, PLAIN_FRAMES)
        rx(dev, f, 9 * S)                             # inside 10 s
        self.assertEqual(dev.signer.counter, 1)

    def test_rule6_and_keepalive_limit_in_the_transport(self):
        hooks = Rec()
        dev = device(hooks)
        ka = pv.split_request(pv.OP_SESSION_CTL, 4, pv.SessionCtl(
            1, 0, 0, 1, bytes(4)).payload())[0]
        dev.receive(ka, 0)                            # slot 1 free
        self.assertEqual(hooks.calls, [])
        hooks.states[1] = "open"
        for i in range(6):
            dev.receive(ka, 1 + i)
        self.assertEqual(len(hooks.calls), 4)         # four per second
        self.assertEqual(dev.transport.keepalive_dropped[1], 2)
        hooks.states[1] = "held"                      # close held: no limit
        close = pv.split_request(pv.OP_SESSION_CTL, 5, pv.SessionCtl(
            1, pv.SUBOP_CLOSE, 0, 2, bytes(4)).payload())[0]
        dev.receive(close, 10)
        self.assertEqual(len(hooks.calls), 5)


class TestRound2(unittest.TestCase):
    """Rulings R45 to R60 (prov-m1-rulings-r2)."""

    def test_r45_resend_stream_never_delays_a_close_first_pass(self):
        """HIGH-1: one unauthenticated RESEND naming frame 0 before every
        provenance slot cannot hold a close in its first pass."""
        dev = device()
        obj = close_object(dev, slot=0)
        dev.transport.submit_close(0, obj, 0)
        out = []
        for i in range(CLOSE_FRAMES + 3):
            at = 10 + i * FEC
            dev.receive(resend(i % 16, pv.KIND_CLOSE, 0, 1, slot=0)[0], at)
            page = dev.claim(at + 1)
            dev.sent(True, at + 1)
            out.append(page)
        first = [p for p in out[:CLOSE_FRAMES]]
        self.assertEqual([p[1] & 0x1F for p in first],
                         list(range(CLOSE_FRAMES)))
        self.assertEqual(pv.join_object(first)[3], obj)
        self.assertEqual([p[1] & 0x1F for p in out[CLOSE_FRAMES:]], [0, 0, 0])

    def test_r46_new_close_first_pass_before_other_close_repair(self):
        """MEDIUM-1: RESENDs of slot 1's held close cannot push slot 0's
        new close past its hold; two closes' repair frames alternate."""
        dev = device(params=model.ModelParams(bucket_burst=64,
                                              bucket_refill_per_s=64))
        tr = dev.transport
        tr.submit_close(1, close_object(dev, slot=1), 0)
        pump(dev, 10, CLOSE_FRAMES)
        t = 10 * S
        rx(dev, resend(1, pv.KIND_CLOSE, 0, (1 << 22) - 1, slot=1), t)
        tr.submit_close(0, close_object(dev, slot=0), t + 1)
        out = pages(pump(dev, t + 10, CLOSE_FRAMES))
        self.assertEqual([(p[1] >> 5) & 1 for p in out], [1] * CLOSE_FRAMES)
        self.assertEqual([p[1] & 0x1F for p in out], list(range(22)))
        rx(dev, resend(2, pv.KIND_CLOSE, 1, 0b111, slot=0), t + 20 * S)
        out = pages(pump(dev, t + 20 * S + 10, 6))
        self.assertEqual([((p[1] >> 5) & 1, p[1] & 0x1F) for p in out],
                         [(1, 0), (0, 0), (1, 1), (0, 1), (1, 2), (0, 2)])

    def test_r59_duplicate_keepalives_are_not_charged(self):
        class Dup(Rec):
            def is_duplicate(self, device, ctl, at):
                return ctl.counter_bits == 1
        hooks = Dup()
        hooks.states[0] = "open"
        dev = device(hooks)
        dup = pv.split_request(pv.OP_SESSION_CTL, 4, pv.SessionCtl(
            0, 0, 0, 1, bytes(4)).payload())[0]
        for i in range(10):
            dev.receive(dup, 1 + i)
        self.assertEqual(dev.transport.keepalive_dropped[0], 0)
        self.assertEqual(len(hooks.calls), 10)
        # Rule 6 before the limit: a free slot's keepalives charge nothing.
        ka1 = pv.split_request(pv.OP_SESSION_CTL, 5, pv.SessionCtl(
            1, 0, 0, 2, bytes(4)).payload())[0]
        for i in range(10):
            dev.receive(ka1, 20 + i)
        self.assertIsNone(dev.transport.ka_tokens[1])

    def test_r60_limits_allow_the_next_event_at_exactly_t(self):
        dev = device()
        tr = dev.transport
        self.assertTrue(tr.duplicate_reply_allowed(0, 0))
        self.assertTrue(tr.duplicate_reply_allowed(0, 4 * S))
        dev.receive(bytes([0xF6, 0x00, 0x01, 0, 0, 0, 0, 0]), 0)
        pump(dev, 10, 1)
        dev.receive(bytes([0xF6, 0x00, 0x02, 0, 0, 0, 0, 0]), 2 * S)
        self.assertEqual(statuses(pump(dev, 2 * S + 10, 1)),
                         [(pv.STATUS_NOT_SUPPORTED, 0x02, 0)])
        rx(dev, get_statement(3), 3 * S)
        pump(dev, 3 * S + 10, PLAIN_FRAMES)
        sign = dev.transport.last_sign
        rx(dev, get_statement(4), sign + 10 * S)
        self.assertIsNotNone(dev.transport.preparing or dev.transport.shared)
        self.assertEqual(dev.signer.counter, 2)

    def test_session_hook_deadlines_and_transport_factory(self):
        class Timed(Rec):
            def __init__(self):
                super().__init__()
                self.due = [300 * S, 8 * 3600 * S]
                self.fired = []

            def deadlines(self, device):
                return self.due[:1]

            def on_timer(self, device, at):
                self.fired.append(at)
                self.due.pop(0)

        class MyTransport(model.Transport):
            pass

        hooks = Timed()
        dev = model.Device(gen.identity(), gen.trainer_state(),
                           update_period=FEC, hooks=hooks,
                           transport_factory=MyTransport)
        self.assertIsInstance(dev.transport, MyTransport)
        dev.advance(300 * S - 1)
        self.assertEqual(hooks.fired, [])
        dev.update(9 * 3600 * S, 100, S)
        self.assertEqual(hooks.fired, [300 * S, 8 * 3600 * S])

    def test_fec_unattached_order_does_not_move(self):
        fec = model.FecSchedule(attached=False)
        for m in range(10):
            fec.command()
            r = fec.next(True)                   # pending, but no client
            if r["slot"] == 3:
                self.assertEqual(r["page"], 71)
        self.assertEqual(fec.last, model.CLASS_PROV)
        fec.attached = True
        fec.command()
        r = fec.next(True)
        while r["slot"] != 3:
            r = fec.next(True)
        self.assertEqual(r["page"], 71)          # round robin from 71


if __name__ == "__main__":
    unittest.main()
