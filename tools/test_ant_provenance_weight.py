# SPDX-License-Identifier: Apache-2.0
"""Class-4 host model, signature, freshness, and transfer tests."""
import os
import sys
import unittest
from dataclasses import replace
from types import SimpleNamespace

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ant_provenance as pv
import ant_provenance_model as model
import ant_provenance_weight as weight
import ant_provenance_weight_verify as verify
import gen_provenance_vectors as base_vectors
import gen_weight_vectors as gen

NONCE = bytes(range(16))
SERVING = pv.ChannelId(0x1234, 0x77, 5)
SIBLING = pv.NO_SIBLING
FW = pv.FirmwareId(1, 4, 0, 1, 1)


def identity():
    root_d = base_vectors.vector_key("root")
    batch_d = base_vectors.vector_key("batch")
    device_d = base_vectors.vector_key("device")
    batch = pv.Certificate(0, pv.key_id(pv.compressed_of(root_d)), 300, 0,
        0, 4, 1, 1, 0, pv.compressed_of(batch_d), batch=True).signed_by(root_d)
    cert = pv.Certificate(0, pv.key_id(batch.public_key), 300, 1, 1, 4, 2,
        1, pv.CLASS_WEIGHT_SCALE, pv.compressed_of(device_d)).signed_by(batch_d)
    return model.DeviceIdentity(device_d, cert, SERVING, SIBLING, FW, 8), cert


class Trust:
    now = 100
    competition = False
    policy = SimpleNamespace(classes=(pv.CLASS_WEIGHT_SCALE,))

    def check_chain(self, cert, race_time, **kwargs):
        return SimpleNamespace(accepted=True, reasons=())


def prepared_scale():
    ident, cert = identity()
    scale = weight.WeightScaleModel(ident, wake_window=800,
        calibration_method=1, calibration_age=0, resolution=1,
        empty_threshold=5)
    scale.zero(6000)
    scale.step_on(7500, 6400)
    scale.set_stable(True, 6410)
    scale.wake(6400)
    return scale, cert


class TestWeightModel(unittest.TestCase):
    def test_frozen_vectors_match_generator_and_digest(self):
        content, digest = gen.vectors()
        vector_file = gen.OUT / "weight-scale.json"
        frozen_file = gen.OUT / "FROZEN"
        self.assertEqual(vector_file.read_text(encoding="utf-8"), content)
        self.assertEqual(frozen_file.read_text(encoding="ascii"),
                         digest + "  weight-scale.json\n")

    def test_wake_statement_is_twenty_frames_and_fits_hold(self):
        scale, _ = prepared_scale()
        obj = scale.request_statement(NONCE, 6600)
        frames = scale.statement_frames(obj)
        self.assertEqual(len(frames), 20)
        self.assertEqual(pv.join_object(frames)[3], obj)
        timing = scale.transfer_timing(start_at=6600, frame_count=len(frames))
        self.assertEqual(timing["duration_c64"], 640)
        self.assertTrue(timing["within_wake_window"])
        self.assertTrue(scale.transfer_fits(start_at=6600, frame_count=20,
                                             dropped=(4, 12)))
        self.assertFalse(scale.transfer_fits(start_at=6600, frame_count=20,
                                              dropped=range(20)))
        repaired = scale.frames_with_loss(frames, dropped=(4, 12))
        self.assertEqual(len(repaired), 22)
        self.assertEqual(repaired[-2:], [frames[4], frames[12]])
        self.assertEqual(pv.Manifest.decode(obj[:pv.MANIFEST_LEN]).cls,
                         pv.CLASS_WEIGHT_SCALE)

    def test_open_and_session_ctl_are_status_only_not_supported(self):
        scale, _ = prepared_scale()
        before = (scale.signer.counter, scale.settings_epoch, scale.weighing_counter)
        self.assertEqual(scale.status_for_op(pv.OP_OPEN_SESSION), pv.STATUS_NOT_SUPPORTED)
        self.assertEqual(scale.status_for_op(pv.OP_SESSION_CTL), pv.STATUS_NOT_SUPPORTED)
        self.assertEqual(before, (scale.signer.counter, scale.settings_epoch,
                                  scale.weighing_counter))

    def test_awake_hold_stops_at_battery_cap(self):
        scale, _ = prepared_scale()
        scale.max_awake_duration = 100
        scale.wake(6400)
        scale.request_statement(NONCE, 6410)
        self.assertEqual(scale.awake_until, 6500)
        scale.request_statement(NONCE, 6490)
        self.assertEqual(scale.awake_until, 6500)
        self.assertFalse(scale.transfer_fits(start_at=6490, frame_count=1))

    def test_nonce_age_strictness_and_hold_reuse(self):
        scale, cert = prepared_scale()
        obj = scale.request_statement(NONCE, 6600)
        replay = verify.WeightReplayState()
        first = verify.verify_weigh_in(cert, obj, trust=Trust(), nonce=NONCE,
            serving=SERVING, now_us=1000, unix_s=100, replay=replay)
        self.assertTrue(first.authenticated)
        self.assertTrue(first.verified)
        self.assertEqual(first.weight_kg, 75.0)
        self.assertEqual(first.issued_at_us, 1000)

        wrong_nonce = verify.verify_weigh_in(cert, obj, trust=Trust(),
            nonce=b"x"*16, serving=SERVING, now_us=1001, unix_s=100)
        self.assertFalse(wrong_nonce.authenticated)

        reused = scale.request_statement(NONCE, 6610)
        held = verify.verify_weigh_in(cert, reused, trust=Trust(), nonce=NONCE,
            serving=SERVING, now_us=1010, unix_s=100, replay=replay)
        self.assertTrue(held.authenticated)
        self.assertFalse(held.verified)
        self.assertIn("weighing counter replay", held.reasons)

        old_scale, old_cert = prepared_scale()
        old_scale.wake(9900)
        old_obj = old_scale.request_statement(NONCE, 10000)
        old = verify.verify_weigh_in(old_cert, old_obj, trust=Trust(), nonce=NONCE,
            serving=SERVING, now_us=1020, unix_s=100)
        self.assertIn("reading exceeds freshness age cap", old.reasons)
        strict = verify.verify_weigh_in(cert, obj, trust=Trust(), nonce=NONCE,
            serving=SERVING, policy=weight.WeightPolicy(strict_after_request=True),
            now_us=1020, unix_s=100)
        self.assertIn("strict freshness requires reading after request", strict.reasons)

    def test_loaded_tare_is_signed_negative_and_calibration_bumps_epoch(self):
        scale, cert = prepared_scale()
        scale.set_load(7000, 6500)
        scale.zero(6501)
        scale.calibrate(method=2)
        self.assertEqual(scale.settings_epoch, 1)
        scale.set_stable(True, 6510)
        obj = scale.request_statement(NONCE, 6600)
        st = pv.PlainStatement.decode(obj)
        self.assertTrue(st.manifest.negative)
        receipt = verify.verify_weigh_in(cert, obj, trust=Trust(), nonce=NONCE,
            serving=SERVING, now_us=2000, unix_s=100)
        self.assertTrue(receipt.authenticated)
        self.assertFalse(receipt.verified)
        self.assertEqual(receipt.settings_epoch, 1)

    def test_weight_sentinel_is_negative_and_strict_can_accept_after_challenge(self):
        scale, cert = prepared_scale()
        scale.weight = weight.WEIGHT_FAILED
        obj = scale.request_statement(NONCE, 6600)
        st = pv.PlainStatement.decode(obj)
        self.assertTrue(st.manifest.negative)
        self.assertTrue(st.manifest.vouch & pv.VOUCH_SENSOR_FAULT)
        sentinel = verify.verify_weigh_in(cert, obj, trust=Trust(), nonce=NONCE,
            serving=SERVING, now_us=1500, unix_s=100)
        self.assertTrue(sentinel.authenticated)
        self.assertFalse(sentinel.verified)
        self.assertIsNone(sentinel.weight_kg)

        good_scale, good_cert = prepared_scale()
        before = good_scale.request_statement(NONCE, 6600)
        before_st = pv.PlainStatement.decode(before)
        post_settings = replace(before_st.manifest.settings, stable_duration=128)
        post_manifest = replace(before_st.manifest, tick=6601, settings=post_settings)
        signature = pv.sign(good_scale.identity.device_d,
            pv.tbs_plain(good_scale.identity.cert_hash,
                         good_scale.identity.serving, NONCE, post_manifest))
        after = pv.PlainStatement(post_manifest, signature).encode()
        strict = verify.verify_weigh_in(good_cert, after, trust=Trust(),
            nonce=NONCE, serving=SERVING,
            policy=weight.WeightPolicy(strict_after_request=True),
            now_us=1600, unix_s=100)
        self.assertTrue(strict.verified)
        self.assertEqual(strict.signed_age_c64, -1)

    def test_loaded_tare_keeps_unloaded_zero_time_and_flag(self):
        scale, _ = prepared_scale()
        scale.set_load(7000, 6500)
        scale.zero(6501)
        self.assertEqual(scale.zero_time, 6000)
        self.assertTrue(scale.zeroed_unloaded)
        self.assertTrue(scale.loaded_tare)
        self.assertEqual(scale.settings_epoch, 0)

    def test_loaded_tare_with_sentinel_keeps_fault_bit(self):
        scale, _ = prepared_scale()
        scale.set_load(7000, 6500)
        scale.zero(6501)
        scale.set_stable(True, 6510)
        scale.weight = weight.WEIGHT_FAILED
        st = pv.PlainStatement.decode(scale.request_statement(NONCE, 6600))
        self.assertTrue(st.manifest.vouch & pv.VOUCH_WEIGHT_LOADED_TARE)
        self.assertTrue(st.manifest.vouch & pv.VOUCH_SENSOR_FAULT)

    def test_class4_manifest_rules(self):
        scale, _ = prepared_scale()
        m = pv.PlainStatement.decode(scale.request_statement(NONCE, 6600)).manifest
        with self.assertRaises(pv.MalformedError):
            replace(m, accumulator=weight.WEIGHT_COMPUTING)
        with self.assertRaises(pv.MalformedError):
            replace(m, accumulator=weight.WEIGHT_FAILED)
        replace(m, accumulator=weight.WEIGHT_FAILED, vouch=pv.VOUCH_SENSOR_FAULT)
        with self.assertRaises(pv.MalformedError):
            replace(m, sibling=pv.ChannelId(1, 0x0B, 5))

    def test_step_off_holds_the_reading_and_ends_its_duration(self):
        scale, cert = prepared_scale()           # stable at 6410
        scale.step_off(6600)
        obj = scale.request_statement(NONCE, 6700)
        self.assertIsNotNone(obj, "a held reading is signable after step-off")
        ws = pv.PlainStatement.decode(obj).manifest.settings
        self.assertEqual(ws.stable_duration, 190)   # ends at the step-off
        self.assertFalse(ws.unloaded_between)    # snapshot from the reading
        r = verify.verify_weigh_in(cert, obj, trust=Trust(), nonce=NONCE,
            serving=SERVING, now_us=1000, unix_s=100)
        self.assertTrue(r.verified, r.reasons)
        # The next reading carries the unload.
        scale.step_on(7400, 6700)
        scale.set_stable(True, 6800)
        ws2 = pv.PlainStatement.decode(
            scale.request_statement(NONCE, 6900)).manifest.settings
        self.assertTrue(ws2.unloaded_between)
        self.assertEqual(ws2.weighing_counter, 2)

    def test_calibration_age_two_clocks(self):
        def receipt(cal_age, **policy):
            scale, cert = prepared_scale()
            scale.calibration_age = cal_age
            obj = scale.request_statement(NONCE, 6600)
            return verify.verify_weigh_in(cert, obj, trust=Trust(), nonce=NONCE,
                serving=SERVING, policy=weight.WeightPolicy(**policy),
                now_us=1000, unix_s=100)
        r = receipt(0x8005)                      # five boots since: accepted
        self.assertTrue(r.verified, r.reasons)
        self.assertEqual(r.to_obj()["calibration_clock"], "boots")
        r = receipt(0x8005, max_calibration_age_boots=4)
        self.assertIn("calibration age (boots since) exceeds policy", r.reasons)
        r = receipt(300, max_calibration_age_ticks=299)
        self.assertIn("calibration age (ticks since) exceeds policy", r.reasons)
        self.assertEqual(r.to_obj()["calibration_clock"], "ticks")
        r = receipt(300, max_calibration_age_boots=0)   # other clock's limit
        self.assertTrue(r.verified, r.reasons)
        r = receipt(pv.CAL_AGE_UNAVAILABLE)
        self.assertIn("calibration age unavailable", r.reasons)
        self.assertIsNone(r.to_obj()["calibration_clock"])

    def test_calibration_epoch_advances(self):
        scale, _ = prepared_scale()
        before = scale.settings_epoch
        scale.calibrate(method=2)
        self.assertEqual(scale.settings_epoch, (before + 1) & 0xffff)


if __name__ == "__main__":
    unittest.main()
