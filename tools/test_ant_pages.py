#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Round-trip every ANT+ page encoder through its decoder, on the host.

Everything else in tools/ needs a board, a driver and usually a second board,
which is why none of it runs in CI. This does:

    python -m unittest discover -s tools -p "test_*.py"

The cases that matter are the wrap cases. An accumulator that wraps at 65536 is
correct for tens of minutes and then produces one absurd sample, and on the air
that is indistinguishable from interference - so it gets tested here, where it
is deterministic, rather than waited for on hardware.
"""

from __future__ import annotations

import dataclasses
import math
import sys
import unittest

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])

import ant_pages as ap  # noqa: E402
import radiant_crypto as rc  # noqa: E402


class TestStandardPower(unittest.TestCase):
    def test_round_trip(self):
        raw = ap.encode_power_std(event_count=7, cadence=80, acc_power=12345,
                                  inst_power=100)
        self.assertEqual(len(raw), 8)
        got = ap.decode_power_std(raw)
        self.assertEqual(got["page"], ap.PAGE_POWER_STANDARD)
        self.assertEqual(got["event_count"], 7)
        self.assertEqual(got["cadence"], 80)
        self.assertEqual(got["acc_power"], 12345)
        self.assertEqual(got["inst_power"], 100)
        self.assertIsNone(got["pedal_power"])

    def test_byte_order_is_little_endian(self):
        raw = ap.encode_power_std(0, None, acc_power=0x1234,
                                  inst_power=0xABCD)
        self.assertEqual(raw[4:6], b"\x34\x12")
        self.assertEqual(raw[6:8], b"\xcd\xab")

    def test_invalid_cadence_survives_the_round_trip(self):
        raw = ap.encode_power_std(0, None, 0, 0)
        self.assertEqual(raw[3], ap.INVALID_U8)
        self.assertIsNone(ap.decode_power_std(raw)["cadence"])

    def test_accumulators_wrap_rather_than_overflow(self):
        raw = ap.encode_power_std(event_count=260, cadence=80,
                                  acc_power=65536 + 42, inst_power=100)
        got = ap.decode_power_std(raw)
        self.assertEqual(got["event_count"], 4)
        self.assertEqual(got["acc_power"], 42)

    def test_delta_across_the_wrap(self):
        # 65500 -> 100 is a delta of 136, not -65400. Getting this wrong is
        # write-back item 1's failure mode in miniature.
        self.assertEqual(ap.delta_u16(100, 65500), 136)
        self.assertEqual(ap.delta_u8(3, 253), 6)
        self.assertEqual(ap.delta_u16(0, 0), 0)


class TestTorquePages(unittest.TestCase):
    def test_round_trip_both_pages(self):
        for page in (ap.PAGE_POWER_WHEEL_TORQUE, ap.PAGE_POWER_CRANK_TORQUE):
            with self.subTest(page=page):
                raw = ap.encode_power_torque(page, event_count=9, ticks=200,
                                             cadence=80, acc_period=40000,
                                             acc_torque=50000)
                got = ap.decode_power_torque(raw)
                self.assertEqual(got["page"], page)
                self.assertEqual(got["event_count"], 9)
                self.assertEqual(got["ticks"], 200)
                self.assertEqual(got["cadence"], 80)
                self.assertEqual(got["acc_period"], 40000)
                self.assertEqual(got["acc_torque"], 50000)

    def test_rejects_a_page_that_is_not_a_torque_page(self):
        with self.assertRaises(ValueError):
            ap.encode_power_torque(ap.PAGE_POWER_STANDARD, 0, 0, None, 0, 0)

    def test_all_accumulators_wrap(self):
        raw = ap.encode_power_torque(ap.PAGE_POWER_CRANK_TORQUE,
                                     event_count=256 + 5, ticks=256 + 6,
                                     cadence=80, acc_period=65536 + 7,
                                     acc_torque=65536 + 8)
        got = ap.decode_power_torque(raw)
        self.assertEqual(got["event_count"], 5)
        self.assertEqual(got["ticks"], 6)
        self.assertEqual(got["acc_period"], 7)
        self.assertEqual(got["acc_torque"], 8)

    def test_power_matches_the_torque_that_produced_it(self):
        # One crank revolution at 80 rpm delivering 100 W: 0.75 s of period,
        # 11.94 Nm of torque. Encode it, decode it, and the reconstructed
        # power should come back within rounding of 100 W.
        watts, rpm = 100.0, 80.0
        torque = ap.torque_nm_for(watts, rpm)
        self.assertAlmostEqual(torque, 11.9366, places=3)

        dt_s = 60.0 / rpm
        d_period = round(2048 * dt_s)
        d_torque = round(32 * torque)

        got = ap.power_from_torque(d_torque, d_period)
        self.assertAlmostEqual(got, watts, delta=0.5)

    def test_power_across_an_accumulator_wrap(self):
        # Same revolution, but positioned so both accumulators wrap inside it.
        before_period, before_torque = 65500, 65520
        d_period, d_torque = 1536, 382
        after_period = (before_period + d_period) % ap.U16_WRAP
        after_torque = (before_torque + d_torque) % ap.U16_WRAP
        self.assertLess(after_period, before_period)
        self.assertLess(after_torque, before_torque)

        got = ap.power_from_torque(ap.delta_u16(after_torque, before_torque),
                                   ap.delta_u16(after_period, before_period))
        self.assertAlmostEqual(got, 100.0, delta=1.0)

    def test_no_new_event_is_an_error_not_a_zero(self):
        with self.assertRaises(ZeroDivisionError):
            ap.power_from_torque(0, 0)


class TestTorqueFrequencyPage(unittest.TestCase):
    def test_round_trip(self):
        raw = ap.encode_power_torque_freq(event_count=11,
                                          slope_tenth_nm_hz=100,
                                          time_stamp=30000,
                                          torque_ticks=40000)
        got = ap.decode_power_torque_freq(raw)
        self.assertEqual(got["page"], ap.PAGE_POWER_TORQUE_FREQ)
        self.assertEqual(got["event_count"], 11)
        self.assertEqual(got["slope_tenth_nm_hz"], 100)
        self.assertEqual(got["time_stamp"], 30000)
        self.assertEqual(got["torque_ticks"], 40000)

    def test_this_page_alone_is_big_endian(self):
        raw = ap.encode_power_torque_freq(0, 0x1234, 0x5678, 0x9ABC)
        self.assertEqual(raw[2:4], b"\x12\x34")
        self.assertEqual(raw[4:6], b"\x56\x78")
        self.assertEqual(raw[6:8], b"\x9a\xbc")

    def test_power_matches_the_torque_that_produced_it(self):
        # One revolution at 80 rpm, 100 W, with a 10.0 Nm/Hz slope.
        watts, rpm = 100.0, 80.0
        slope_tenth = 100                       # 10.0 Nm/Hz
        torque = ap.torque_nm_for(watts, rpm)
        elapsed_s = 60.0 / rpm
        d_time = round(2000 * elapsed_s)
        d_ticks = round(torque * (slope_tenth / 10.0) * elapsed_s)

        got = ap.power_from_torque_freq(1, d_time, d_ticks, slope_tenth)
        self.assertAlmostEqual(got, watts, delta=1.0)


class TestCombinedSpeedCadence(unittest.TestCase):
    def test_round_trip(self):
        raw = ap.encode_bsc_combined(cad_event_time=1000, cad_revs=20,
                                     spd_event_time=1100, spd_revs=30)
        self.assertEqual(len(raw), 8)
        got = ap.decode_bsc_combined(raw)
        self.assertEqual(got["cad_event_time"], 1000)
        self.assertEqual(got["cad_revs"], 20)
        self.assertEqual(got["spd_event_time"], 1100)
        self.assertEqual(got["spd_revs"], 30)

    def test_cadence_lives_in_the_first_four_bytes(self):
        # aerosense reads only [4..7] and calls it a speed sensor, so the
        # cadence half is dropped in silence. Pin the layout down here so the
        # replay test that proves that has something to point at.
        raw = ap.encode_bsc_combined(0xAAAA, 0xBBBB, 0xCCCC, 0xDDDD)
        self.assertEqual(raw[0:2], b"\xaa\xaa")
        self.assertEqual(raw[2:4], b"\xbb\xbb")
        self.assertEqual(raw[4:6], b"\xcc\xcc")
        self.assertEqual(raw[6:8], b"\xdd\xdd")

    def test_there_is_no_page_number_byte(self):
        # A cadence event time whose low byte happens to be 0x10 would decode
        # as a standard power page under a byte-0 dispatch. decode() must not
        # do that when told the device type.
        raw = ap.encode_bsc_combined(cad_event_time=0x2010, cad_revs=1,
                                     spd_event_time=0x2010, spd_revs=1)
        self.assertEqual(raw[0], ap.PAGE_POWER_STANDARD)
        got = ap.decode(raw, ap.BSC_COMBINED_DEVICE_TYPE)
        self.assertIsNone(got["page"])
        self.assertEqual(got["cad_event_time"], 0x2010)

    def test_cadence_and_speed_from_deltas(self):
        # 80 rpm is one revolution every 0.75 s, which is 768 counts of 1024.
        self.assertAlmostEqual(ap.cadence_rpm_from(1, 768), 80.0, places=6)
        # Same wheel period with a 2.105 m circumference.
        self.assertAlmostEqual(ap.speed_mps_from(1, 768, 2.105),
                               2.105 / 0.75, places=6)

    def test_across_the_event_time_wrap(self):
        before, after = 65500, (65500 + 768) % ap.U16_WRAP
        self.assertLess(after, before)
        self.assertAlmostEqual(
            ap.cadence_rpm_from(1, ap.delta_u16(after, before)), 80.0,
            places=6)


class TestBscStandalonePages(unittest.TestCase):
    """Vectors shared byte for byte with radiant/tests/src/test_profile_bsc.c."""

    def test_combined_vector(self):
        raw = ap.encode_bsc_combined(cad_event_time=0x2010, cad_revs=0x0123,
                                     spd_event_time=0xABCD, spd_revs=0x4567)
        self.assertEqual(raw.hex(), "10202301cdab6745")
        self.assertEqual(ap.decode_bsc_combined(raw), {
            "cad_event_time": 0x2010, "cad_revs": 0x0123,
            "spd_event_time": 0xABCD, "spd_revs": 0x4567})

    def test_page0_vector(self):
        raw = ap.encode_bsc_page0(toggle=1, event_time=0x1234, revs=0x0056)
        self.assertEqual(raw.hex(), "80ffffff34125600")
        self.assertEqual(ap.decode(raw, ap.BSC_SPEED_DEVICE_TYPE), {
            "toggle": 1, "page": 0, "event_time": 0x1234, "revs": 0x0056})

    def test_page1_vector(self):
        raw = ap.encode_bsc_page1(toggle=0, operating_s=2000000,
                                  event_time=0x1234, revs=0x0056)
        self.assertEqual(raw.hex(), "0140420f34125600")
        self.assertEqual(ap.decode(raw, ap.BSC_SPEED_DEVICE_TYPE), {
            "toggle": 0, "page": 1, "event_time": 0x1234, "revs": 0x0056,
            "operating_s": 2000000})

    def test_page2_vector(self):
        raw = ap.encode_bsc_page2(toggle=1, manufacturer_id=0x01,
                                  serial_hi=0xBEEF, event_time=0x1234,
                                  revs=0x0056)
        self.assertEqual(raw.hex(), "8201efbe34125600")
        self.assertEqual(ap.decode(raw, ap.BSC_SPEED_DEVICE_TYPE), {
            "toggle": 1, "page": 2, "event_time": 0x1234, "revs": 0x0056,
            "manufacturer_id": 0x01, "serial_hi": 0xBEEF})

    def test_page3_vector(self):
        raw = ap.encode_bsc_page3(toggle=0, hw_version=0x05, sw_version=0x0A,
                                  model_number=0x11, event_time=0x1234,
                                  revs=0x0056)
        self.assertEqual(raw.hex(), "03050a1134125600")
        self.assertEqual(ap.decode(raw, ap.BSC_SPEED_DEVICE_TYPE), {
            "toggle": 0, "page": 3, "event_time": 0x1234, "revs": 0x0056,
            "hw_version": 0x05, "sw_version": 0x0A, "model_number": 0x11})

    def test_page4_is_unknown_not_misdecoded(self):
        raw = bytes.fromhex("04ffffff34125600")
        got = ap.decode(raw, ap.BSC_SPEED_DEVICE_TYPE)
        self.assertEqual(got, {"page": 4, "raw": raw,
                               "event_time": 0x1234, "revs": 0x0056})

    def test_legacy_frame_keeps_its_measurement(self):
        # A legacy sensor's byte 0 is garbage (0xFF -> "page" 0x7F); bytes
        # 4..7 are still the event time and revolution count.
        raw = bytes.fromhex("ffffffff34125600")
        got = ap.decode(raw, ap.BSC_CADENCE_DEVICE_TYPE)
        self.assertEqual(got["event_time"], 0x1234)
        self.assertEqual(got["revs"], 0x0056)
        self.assertNotIn("toggle", got)

    def test_cadence_and_speed_decode_identically(self):
        for hex_page in ("80ffffff34125600", "0140420f34125600",
                         "8201efbe34125600", "03050a1134125600",
                         "04ffffff34125600"):
            raw = bytes.fromhex(hex_page)
            self.assertEqual(ap.decode(raw, ap.BSC_CADENCE_DEVICE_TYPE),
                             ap.decode(raw, ap.BSC_SPEED_DEVICE_TYPE),
                             hex_page)


class TestHeartRatePages(unittest.TestCase):
    """Device type 0x78. The tightest page namespace here, and the one whose
    byte 0 is not simply a page number."""

    TAIL = dict(event_time=0x1234, beat_count=200, computed_hr=145)

    def test_round_trip_every_page(self):
        cases = [
            (ap.encode_hr_default(**self.TAIL), ap.PAGE_HR_DEFAULT, {}),
            (ap.encode_hr_cumulative_time(0x0A0B0C, **self.TAIL),
             ap.PAGE_HR_CUMULATIVE_TIME, {"operating_time": 0x0A0B0C}),
            (ap.encode_hr_manufacturer(0x2B, 0x4455, **self.TAIL),
             ap.PAGE_HR_MANUFACTURER,
             {"manufacturer_id": 0x2B, "serial_upper16": 0x4455}),
            (ap.encode_hr_product(3, 7, 9, **self.TAIL), ap.PAGE_HR_PRODUCT,
             {"hw_version": 3, "sw_version": 7, "model_number": 9}),
            (ap.encode_hr_previous_beat(0x1200, **self.TAIL),
             ap.PAGE_HR_PREVIOUS_BEAT, {"previous_event_time": 0x1200}),
            (ap.encode_hr_capabilities(supported=8, enabled=8, **self.TAIL),
             ap.PAGE_HR_CAPABILITIES,
             {"features_supported": 8, "features_enabled": 8}),
            (ap.encode_hr_battery(80, volts=3.5, status=2, **self.TAIL),
             ap.PAGE_HR_BATTERY,
             {"battery_level": 80, "battery_volts": 3.5,
              "battery_status": 2}),
            (ap.encode_hr_battery(None, **self.TAIL), ap.PAGE_HR_BATTERY,
             {"battery_level": None, "battery_volts": None,
              "battery_status": 7}),
            (ap.encode_hr_device_info(True, **self.TAIL),
             ap.PAGE_HR_DEVICE_INFO, {"beat_time_type": 1}),
        ]
        for raw, page, extra in cases:
            with self.subTest(page=page):
                self.assertEqual(len(raw), 8)
                got = ap.decode(raw, ap.HRM_DEVICE_TYPE)
                self.assertEqual(got["page"], page)
                self.assertFalse(got["toggle"])
                self.assertEqual(got["event_time"], 0x1234)
                self.assertEqual(got["beat_count"], 200)
                self.assertEqual(got["computed_hr"], 145)
                for key, value in extra.items():
                    self.assertEqual(got[key], value)

    def test_the_shared_tail_is_the_same_four_bytes_on_every_page(self):
        # A page that moved bytes [4..7] would not be a new page, it would be a
        # broken sensor. This is the assertion that says so.
        pages = [
            ap.encode_hr_default(**self.TAIL),
            ap.encode_hr_cumulative_time(1, **self.TAIL),
            ap.encode_hr_manufacturer(1, 2, **self.TAIL),
            ap.encode_hr_product(1, 2, 3, **self.TAIL),
            ap.encode_hr_previous_beat(1, **self.TAIL),
        ]
        tails = {raw[4:] for raw in pages}
        self.assertEqual(len(tails), 1, "bytes [4..7] differ between pages")

    def test_the_high_bit_of_byte_zero_is_the_toggle_not_the_page(self):
        plain = ap.encode_hr_default(**self.TAIL)
        toggled = ap.encode_hr_default(toggle=True, **self.TAIL)
        self.assertEqual(plain[0], 0x00)
        self.assertEqual(toggled[0], 0x80)
        # Same page, both times. A decoder that read the raw byte would report
        # page 0x80 for half the stream and find no heart rate in it.
        for raw in (plain, toggled):
            self.assertEqual(ap.decode(raw, ap.HRM_DEVICE_TYPE)["page"],
                             ap.PAGE_HR_DEFAULT)
        self.assertTrue(ap.decode(toggled, ap.HRM_DEVICE_TYPE)["toggle"])
        self.assertEqual(plain[1:], toggled[1:])

    def test_a_page_number_that_needs_bit_seven_is_refused(self):
        with self.assertRaises(ValueError):
            ap._hr_page(0x80, bytes(3), 0, 0, 0, False)

    def test_a_missing_reading_is_zero_not_the_u8_sentinel(self):
        raw = ap.encode_hr_default(event_time=0, beat_count=0,
                                   computed_hr=None)
        self.assertEqual(raw[7], 0)
        self.assertIsNone(ap.decode(raw, ap.HRM_DEVICE_TYPE)["computed_hr"])
        # 0xFF is a real 255 bpm here, not "not reported".
        self.assertEqual(
            ap.decode(ap.encode_hr_default(event_time=0, beat_count=0,
                                           computed_hr=255),
                      ap.HRM_DEVICE_TYPE)["computed_hr"], 255)

    def test_bpm_from_the_accumulators_matches_the_computed_byte(self):
        # 145 bpm is one beat every 1024 * 60 / 145 = 423.7 counts.
        before = ap.encode_hr_default(event_time=1000, beat_count=10,
                                      computed_hr=145)
        after = ap.encode_hr_default(event_time=1000 + 4237, beat_count=20,
                                     computed_hr=145)
        a = ap.decode(before, ap.HRM_DEVICE_TYPE)
        b = ap.decode(after, ap.HRM_DEVICE_TYPE)
        bpm = ap.heart_rate_bpm_from(
            ap.delta_u8(b["beat_count"], a["beat_count"]),
            ap.delta_u16(b["event_time"], a["event_time"]))
        self.assertAlmostEqual(bpm, 145.0, delta=0.1)

    def test_the_event_time_wrap_is_taken_in_sixteen_bits(self):
        a = ap.decode(ap.encode_hr_default(event_time=65500, beat_count=250,
                                           computed_hr=60),
                      ap.HRM_DEVICE_TYPE)
        b = ap.decode(ap.encode_hr_default(event_time=100, beat_count=2,
                                           computed_hr=60),
                      ap.HRM_DEVICE_TYPE)
        self.assertEqual(ap.delta_u16(b["event_time"], a["event_time"]), 136)
        self.assertEqual(ap.delta_u8(b["beat_count"], a["beat_count"]), 8)

    def test_a_common_page_on_this_device_type_still_carries_the_toggle(self):
        raw = bytearray(ap.encode_common_80(1, 2, 3))
        raw[0] |= ap.HR_PAGE_TOGGLE
        got = ap.decode(bytes(raw), ap.HRM_DEVICE_TYPE)
        self.assertEqual(got["page"], ap.PAGE_COMMON_MANUFACTURER)
        self.assertTrue(got["toggle"])
        self.assertEqual(got["manufacturer_id"], 2)

    def test_the_permitted_periods_are_a_closed_set(self):
        # A wrong period is the one setting in this whole layer a receiver
        # cannot skip past: the channel does not open at all.
        self.assertEqual(ap.HRM_PERIODS, (8070, 16140, 32280))
        self.assertEqual(ap.HRM_PERIOD, 8070)
        self.assertEqual(ap.HRM_PERIOD_HALF, 2 * ap.HRM_PERIOD)
        self.assertEqual(ap.HRM_PERIOD_QUARTER, 4 * ap.HRM_PERIOD)
        self.assertEqual(ap.BPWR_PERIODS, (8182,))


class TestRunningDynamicsPages(unittest.TestCase):
    """
    The vectors here are hand-placed bit patterns, not encoder output fed back
    to the decoder: a round trip agrees with itself whichever way the two split
    fields were read, and three of this profile's fields are split across a
    byte boundary in a direction that is easy to reverse.
    """

    def test_page_a_bit_placement(self):
        # Cadence 180.25 strides/min = 5768 in 1/32; VO 96.5 mm = 386 quarters;
        # GCT 261 ms; stance 35.75 % = 143 quarters; 100 steps.
        raw = ap.encode_rd_a(cadence_32=5768, vert_osc_quarter_mm=386,
                             gct_ms=261, stance_quarter=143, step_count=100)
        self.assertEqual(raw[0], 0x00)
        self.assertEqual(raw[1], 180)           # integer strides/min
        self.assertEqual(raw[2] & 0x1F, 8)      # 8/32 = 0.25
        self.assertEqual(raw[2] & 0x80, 0)      # bit 7 reserved, set to 0
        # Vertical oscillation: 386 quarters = 96 mm remainder 2.
        self.assertEqual(raw[3], 96)
        self.assertEqual(raw[4] & 0x07, 0)      # 96 needs no high bits
        self.assertEqual((raw[4] >> 3) & 0x03, 2)
        # Ground contact time keeps its THREE LOW bits in byte 4.
        self.assertEqual((raw[4] >> 5) & 0x07, 261 & 0x07)
        self.assertEqual(raw[5], 261 >> 3)
        # Stance 143 quarters = 35 % remainder 3 (binary 11), split low bit
        # first across the byte boundary.
        self.assertEqual(raw[6] & 0x7F, 35)
        self.assertEqual((raw[6] >> 7) & 0x01, 1)   # fraction bit 0
        self.assertEqual(raw[7] & 0x01, 1)          # fraction bit 1
        self.assertEqual((raw[7] >> 1) & 0x7F, 100)

    def test_page_a_round_trip(self):
        raw = ap.encode_rd_a(cadence_32=5768, vert_osc_quarter_mm=386,
                             gct_ms=261, stance_quarter=143, step_count=100,
                             walking=True, bidirectional=True)
        got = ap.decode_rd_a(raw)
        self.assertEqual(got["cadence_32"], 5768)
        self.assertEqual(got["vert_osc_quarter_mm"], 386)
        self.assertEqual(got["gct_ms"], 261)
        self.assertEqual(got["stance_quarter"], 143)
        self.assertEqual(got["step_count"], 100)
        self.assertTrue(got["walking"])
        self.assertTrue(got["bidirectional"])

    def test_page_a_gct_uses_the_full_eleven_bits(self):
        raw = ap.encode_rd_a(cadence_32=0, vert_osc_quarter_mm=0, gct_ms=2047,
                             stance_quarter=0, step_count=0)
        self.assertEqual(ap.decode_rd_a(raw)["gct_ms"], 2047)

    def test_page_a_invalid_is_zero_not_ff(self):
        """Every measurement on this profile spells invalid as ZERO."""
        raw = ap.encode_rd_a(cadence_32=0, vert_osc_quarter_mm=0, gct_ms=0,
                             stance_quarter=0, step_count=0)
        got = ap.decode_rd_a(raw)
        self.assertEqual(got["cadence_32"], ap.RD_INVALID)
        self.assertEqual(got["vert_osc_quarter_mm"], ap.RD_INVALID)
        self.assertEqual(got["stance_quarter"], ap.RD_INVALID)
        self.assertNotIn(ap.INVALID_U8, raw[1:])

    def test_page_b_bit_placement(self):
        # Balance 49.5 % = 1584 in 1/32; vertical ratio 7.75 % = 248; step
        # length 1200 mm.
        raw = ap.encode_rd_b(balance_32=1584, vert_ratio_32=248,
                             step_length_mm=1200, session_leader=0x1234)
        self.assertEqual(raw[0], 0x01)
        self.assertEqual(raw[1] & 0x7F, 49)
        # 1584 = 49*32 + 16, so the 5-bit fraction is 16 = 0b10000: bit 0 is 0
        # and the four high bits are 0b1000.
        self.assertEqual((raw[1] >> 7) & 0x01, 0)
        self.assertEqual(raw[2] & 0x0F, 8)
        self.assertEqual((raw[2] >> 4) & 0x0F, 7 & 0x0F)   # ratio low nibble
        self.assertEqual(raw[3] & 0x07, 7 >> 4)            # ratio high bits
        self.assertEqual((raw[3] >> 3) & 0x1F, 248 % 32)
        self.assertEqual(raw[4], 1200 & 0xFF)
        self.assertEqual(raw[5] & 0x1F, 1200 >> 8)
        # Page 0x01's two reserved bits are 0b11, where page 0x00's one
        # reserved bit is 0.
        self.assertEqual(raw[5] & 0xC0, 0xC0)
        self.assertEqual(raw[5] & 0x20, 0)                 # right side up
        self.assertEqual(raw[6], 0x34)
        self.assertEqual(raw[7], 0x12)

    def test_page_b_round_trip(self):
        raw = ap.encode_rd_b(balance_32=1584, vert_ratio_32=248,
                             step_length_mm=1200, session_leader=0x1234,
                             upside_down=True)
        got = ap.decode_rd_b(raw)
        self.assertEqual(got["balance_32"], 1584)
        self.assertEqual(got["vert_ratio_32"], 248)
        self.assertEqual(got["step_length_mm"], 1200)
        self.assertEqual(got["session_leader"], 0x1234)
        self.assertTrue(got["upside_down"])

    def test_balance_fraction_is_split_low_bit_first(self):
        """The bug this catches is wrong only when the low bit is set."""
        # 32 % + 1/32: fraction 1, so bit 0 is set and the high nibble is 0.
        raw = ap.encode_rd_b(balance_32=32 * 32 + 1, vert_ratio_32=0,
                             step_length_mm=0)
        self.assertEqual((raw[1] >> 7) & 0x01, 1)
        self.assertEqual(raw[2] & 0x0F, 0)
        self.assertEqual(ap.decode_rd_b(raw)["balance_32"], 32 * 32 + 1)

    def test_hr_rd_strap_reports_the_invalid_leader(self):
        raw = ap.encode_rd_b(balance_32=0, vert_ratio_32=0, step_length_mm=0,
                             session_leader=ap.RD_LEADER_HR_RD)
        self.assertEqual(ap.decode_rd_b(raw)["session_leader"], 0xFFFF)

    def test_percentage_reserved_range_is_refused(self):
        with self.assertRaises(ValueError):
            ap.encode_rd_a(cadence_32=0, vert_osc_quarter_mm=0, gct_ms=0,
                           stance_quarter=101 * 4, step_count=0)
        with self.assertRaises(ValueError):
            ap.encode_rd_b(balance_32=101 * 32, vert_ratio_32=0,
                           step_length_mm=0)

    def test_speed_page_and_its_two_sentinels(self):
        raw = ap.encode_rd_speed(3 * 256 + 128)        # 3.5 m/s
        self.assertEqual(ap.decode_rd_speed(raw)["speed_256"], 3 * 256 + 128)
        self.assertEqual(raw[3:], bytes([ap.INVALID_U8] * 5))

        invalid = ap.encode_rd_speed(None)
        self.assertEqual(invalid[1], 0xFF)
        self.assertEqual(invalid[2], 0xFF)
        self.assertIsNone(ap.decode_rd_speed(invalid)["speed_256"])

        # Either sentinel alone invalidates the reading, and they are different
        # values in different widths.
        half = bytearray(ap.encode_rd_speed(3 * 256 + 128))
        half[1] = (half[1] & 0xF0) | ap.RD_SPEED_INVALID_INT
        self.assertIsNone(ap.decode_rd_speed(bytes(half))["speed_256"])

    def test_speed_stops_below_fifteen_metres_per_second(self):
        with self.assertRaises(ValueError):
            ap.encode_rd_speed(15 * 256)

    def test_leader_request_refuses_the_invalid_id(self):
        raw = ap.encode_rd_leader_request(0x2A2B)
        self.assertEqual(ap.decode_rd_leader_request(raw)["leader_id"], 0x2A2B)
        with self.assertRaises(ValueError):
            ap.encode_rd_leader_request(ap.RD_LEADER_NONE)

    def test_open_channel_page(self):
        raw = ap.encode_rd_open_channel(0xAABBCC, rf_freq=61)
        got = ap.decode_rd_open_channel(raw)
        self.assertEqual(got["page"], 0x4A)
        self.assertEqual(got["leader_id_24"], 0xAABBCC)
        self.assertEqual(got["device_type"], ap.RD_DEVICE_TYPE)
        self.assertEqual(got["rf_freq"], 61)
        self.assertEqual(got["period"], ap.RD_PERIOD_HR_RD)
        with self.assertRaises(ValueError):
            ap.encode_rd_open_channel(0, rf_freq=57)   # the ANT+ frequency is
                                                       # not a legal RD channel
        with self.assertRaises(ValueError):
            ap.encode_rd_open_channel(0, rf_freq=61, period=4096)

    def test_rf_enumeration_is_not_sorted(self):
        """Code 3 is 2475 MHz and code 4 is 2461 MHz. Not a transcription slip."""
        self.assertEqual(ap.rd_rf_from_hr_page4(3), 75)
        self.assertEqual(ap.rd_rf_from_hr_page4(4), 61)
        self.assertEqual(ap.rd_rf_from_hr_page4(1), 3)
        self.assertEqual(ap.rd_rf_from_hr_page4(2), 39)

    def test_rf_enumeration_refuses_to_interpret_anything_else(self):
        # 0 is "not open"; 0xFF and everything else is manufacturer-specific
        # data on a strap without running dynamics, and the profile forbids
        # interpreting it. Both answer None so that is the default.
        self.assertIsNone(ap.rd_rf_from_hr_page4(0))
        self.assertIsNone(ap.rd_rf_from_hr_page4(ap.INVALID_U8))
        self.assertIsNone(ap.rd_rf_from_hr_page4(57))

    def test_page_numbers_are_eight_bit_here(self):
        """No page-change toggle on this device type, unlike 0x78."""
        raw = ap.encode_rd_open_channel(1, rf_freq=39)
        self.assertEqual(raw[0], ap.PAGE_RD_OPEN_CHANNEL)
        self.assertEqual(raw[0] & ap.HR_PAGE_TOGGLE, 0)

    def test_periods(self):
        self.assertEqual(ap.RD_PERIOD, 4096)
        self.assertEqual(ap.RD_PERIOD_HR_RD, ap.HRM_PERIOD)
        self.assertEqual(ap.RD_PERIODS, (4096, 8070))

    def test_page_88_layout(self):
        # Table 6-15, hand-placed; test_profile_rd.c test_page_88_layout has
        # the same vector.
        self.assertEqual(ap.encode_common_88(5),
                         bytes([0x58, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x05]))
        self.assertEqual(ap.decode_common_88(ap.encode_common_88(9))["location"], 9)
        with self.assertRaises(ValueError):
            ap.encode_common_88(256)

    def test_page_70_request_layout(self):
        # Table 6-14; test_profile_rd.c test_page_70_parser has this vector.
        self.assertEqual(ap.encode_common_70(0x58, count=4, acked=True),
                         bytes([0x46, 0xFF, 0xFF, 0xFF, 0xFF, 0x84, 0x58, 0x01]))

    def test_open_channel_reply(self):
        # test_profile_rd_session.c test_open_cmd_reply_body.
        self.assertEqual(ap.encode_rd_open_channel_reply(None),
                         bytes([0x4A, 0, 0, 0, 0x1E, 0xFF, 0x86, 0x1F]))
        self.assertEqual(ap.encode_rd_open_channel_reply(0xABCDEF, 61),
                         bytes([0x4A, 0xEF, 0xCD, 0xAB, 0x1E, 61, 0x86, 0x1F]))

    def test_close_session_and_timers(self):
        self.assertEqual(ap.PAGE_RD_CLOSE_SESSION, 0x4B)
        self.assertEqual(ap.decode(bytes([0x4B] + [0xFF] * 7),
                                   ap.RD_DEVICE_TYPE)["page"], 0x4B)
        self.assertGreater(ap.RD_LEADER_TIMEOUT_DEFAULT_MS,
                           ap.RD_LEADER_TIMEOUT_MIN_MS)
        self.assertEqual((ap.RD_SESSION_FIRST_PING_MS, ap.RD_SESSION_PING_MS),
                         (30000, 10000))

    def test_cadence_type_allocated(self):
        self.assertEqual(ap.TLM_TYPES[0x29], ("cadence", "1/min"))
        self.assertEqual(ap.TLM_TYPES[0x27], ("time interval", "s"))


class TestLevPages(unittest.TestCase):
    """ANT+ Light Electric Vehicle. The golden vectors are shared byte for
    byte with radiant/tests/src/test_profile_lev.c. Change both or neither."""

    P1 = bytes([0x01, 0x3C, 0x11, 0x0A, 0xD6, 0x00, 0xFD, 0xF0])
    P2 = bytes([0x02, 0x40, 0xE2, 0x01, 0x2D, 0xF0, 0xFD, 0xF0])
    P34 = bytes([0x22, 0x40, 0xE2, 0x01, 0x7D, 0xF0, 0xFD, 0xF0])
    P3 = bytes([0x03, 0x57, 0x11, 0x0A, 0xD6, 0x28, 0xFD, 0xF0])
    P4 = bytes([0x04, 0xFF, 0x2C, 0x21, 0x7D, 0x92, 0x0B, 0x02])
    P5 = bytes([0x05, 0xFF, 0x22, 0x30, 0xF8, 0xFF, 0xFF, 0xFF])
    P16 = bytes([0x10, 0x30, 0xF8, 0x18, 0x19, 0x01, 0xFF, 0x00])
    EBIKE = bytes([0xFB, 0x52, 0x01, 0x07, 0x88, 0xFF, 0xF0, 0xFF])

    def test_ebike_page(self):
        self.assertEqual(ap.encode_lev_ebike(3, 1, -120, 0xFFF0), self.EBIKE)
        self.assertEqual(ap.decode(self.EBIKE, ap.LEV_DEVICE_TYPE),
                         {"page": 0xFB, "charger": "charging",
                          "walk_assist": "inactive", "motor_w": -120,
                          "motor_energy": 0xFFF0})
        none = ap.encode_lev_ebike(0, 2, None, 7)
        self.assertEqual(none[3:6], b"\x08\x00\x80")
        for low in (0x00, 0x01, 0x02):      # every "no value" sentinel
            body = none[:4] + bytes([low, 0x80]) + none[6:]
            d = ap.decode(body, ap.LEV_DEVICE_TYPE)
            self.assertIsNone(d["motor_w"])
            self.assertIsNone(d["motor_energy"])
        edge = none[:4] + b"\x03\x80" + none[6:]
        self.assertEqual(ap.decode(edge, ap.LEV_DEVICE_TYPE)["motor_w"],
                         ap.LEV_MOTOR_W_MIN)
        tolerant = ap.decode(self.EBIKE[:3] + b"\xFE" + self.EBIKE[4:],
                             ap.LEV_DEVICE_TYPE)
        self.assertEqual((tolerant["charger"], tolerant["walk_assist"]),
                         ("connected", "unknown"))

    def test_ebike_page_of_another_manufacturer_stays_raw(self):
        for offset in (1, 2):
            body = bytearray(self.EBIKE)
            body[offset] += 1
            self.assertEqual(ap.decode(bytes(body), ap.LEV_DEVICE_TYPE),
                             {"page": 0xFB, "raw": bytes(body)})

    def test_ebike_energy_delta_is_signed(self):
        for now, before, joules in ((75, 0, 750), (0, 25, -250), (100, 65500, 1360),
                                    (65500, 100, -1360), (0x7FFF, 0, 327670)):
            with self.subTest(now=now, before=before):
                self.assertEqual(ap.lev_motor_energy_delta_j(now, before), joules)

    def test_golden_encoders(self):
        travel = ap.lev_pack_travel_mode(2, 1)
        system = ap.LEV_SYS_LIGHT_ON | ap.LEV_SYS_TURN_LEFT
        gear = ap.lev_pack_gear(True, True, 5, 2)
        self.assertEqual(ap.encode_lev_page1(
            ap.lev_pack_temperature(False, 3, True, 4), travel, system, gear,
            0, 253), self.P1)
        self.assertEqual(ap.encode_lev_page2(123456, 45, 253), self.P2)
        self.assertEqual(ap.encode_lev_page34(123456, 125, 253), self.P34)
        self.assertEqual(ap.encode_lev_page3(87, False, travel, system, gear,
                                             40, 253), self.P3)
        self.assertEqual(ap.encode_lev_page4(300, 0x27D, 146, 523), self.P4)
        self.assertEqual(ap.encode_lev_page5(4, 2, 2096), self.P5)
        self.assertEqual(ap.encode_lev_display(
            2096, ap.lev_pack_travel_mode(3, 0),
            ap.lev_pack_command(4, 1, ap.LEV_SYS_LIGHT_ON | ap.LEV_SYS_TURN_RIGHT),
            255), self.P16)

    def test_decode_dispatches_on_device_type(self):
        p1 = ap.decode(self.P1, ap.LEV_DEVICE_TYPE)
        self.assertEqual(p1["speed_kmh"], 25.3)
        self.assertEqual(p1["motor_temperature"], "warm")
        self.assertTrue(p1["battery_overheat"])
        self.assertEqual(p1["battery_temperature"], "warm/hot")
        self.assertEqual((p1["assist_level"], p1["regen_level"]), (2, 1))
        self.assertTrue(p1["light_on"] and p1["turn_left"])
        self.assertFalse(p1["turn_right"])
        self.assertEqual((p1["rear_gear"], p1["front_gear"]), (5, 2))
        self.assertEqual(p1["error_name"], "none")

        p2 = ap.decode(self.P2, ap.LEV_DEVICE_TYPE)
        self.assertEqual((p2["odometer_km"], p2["range_km"]), (1234.56, 45))
        self.assertEqual(ap.decode(self.P34, ap.LEV_DEVICE_TYPE)["fuel_wh_per_km"],
                         12.5)
        p3 = ap.decode(self.P3, ap.LEV_DEVICE_TYPE)
        self.assertEqual((p3["soc_pct"], p3["assist_pct"]), (87, 40))
        self.assertFalse(p3["battery_empty"])
        p4 = ap.decode(self.P4, ap.LEV_DEVICE_TYPE)
        self.assertEqual(p4["charge_cycles"], 300)
        self.assertEqual(p4["fuel_wh_per_km"], 63.7)
        self.assertEqual(p4["battery_v"], 36.5)
        self.assertEqual(p4["charge_distance_km"], 52.3)
        p5 = ap.decode(self.P5, ap.LEV_DEVICE_TYPE)
        self.assertEqual((p5["assist_modes"], p5["regen_modes"], p5["wheel_mm"]),
                         (4, 2, 2096))
        p16 = ap.decode(self.P16, ap.LEV_DEVICE_TYPE)
        self.assertEqual((p16["rear_gear"], p16["front_gear"]), (4, 1))
        self.assertTrue(p16["light_on"] and p16["turn_right"])
        self.assertEqual(p16["assist_level"], 3)

    def test_unknown_sentinels(self):
        self.assertIsNone(ap.decode(ap.encode_lev_page2(0, 0, 0),
                                    ap.LEV_DEVICE_TYPE)["range_km"])
        self.assertIsNone(ap.decode(ap.encode_lev_page4(0, 0, 0, 0),
                                    ap.LEV_DEVICE_TYPE)["battery_v"])
        unset = ap.encode_lev_display(ap.LEV_WHEEL_NOT_SET,
                                      ap.LEV_TRAVEL_MODE_UNSET, 0, 1)
        self.assertEqual(unset[1:4], b"\xFF\xFF\xFF")
        d = ap.decode(unset, ap.LEV_DEVICE_TYPE)
        self.assertIsNone(d["wheel_mm"])
        self.assertFalse(d["travel_mode_set"])

    def test_page_4_byte_3_holds_two_nibbles(self):
        raw = ap.encode_lev_page4(0xABC, 0x123, 0, 0)
        self.assertEqual(raw[3], 0x1A)

    def test_twelve_bit_fields_refuse_overflow(self):
        with self.assertRaises(ValueError):
            ap.encode_lev_page1(0, 0, 0, 0, 0, 4096)
        with self.assertRaises(ValueError):
            ap.encode_lev_page2(1 << 24, 0, 0)
        with self.assertRaises(ValueError):
            ap.encode_lev_display(0, 0, 0x0400, 0)

    def test_encoders_refuse_what_the_c_encoders_refuse(self):
        bad = [
            (ap.encode_lev_page1, (0x60, 0, 0, 0, 0, 0)),      # motor temp level 6
            (ap.encode_lev_page1, (0x07, 0, 0, 0, 0, 0)),      # battery temp level 7
            (ap.encode_lev_page1, (0, 0xC0, 0, 0, 0, 0)),      # travel mode bits 7..6
            (ap.encode_lev_page1, (0, 0, 0x20, 0, 0, 0)),      # system bits 7..5
            (ap.encode_lev_page3, (50, False, 0x40, 0, 0, 0, 0)),
            (ap.encode_lev_page3, (50, False, 0, 0x80, 0, 0, 0)),
            (ap.encode_lev_page3, (50, False, 0, 0, 0, 101, 0)),  # assist %
            (ap.encode_lev_display, (0, 0xC1, 0, 0)),          # travel mode bits 7..6
            (ap.encode_lev_page4, (0, 0, 256, 0)),             # voltage wrapped to 0
            (ap.encode_lev_page4, (0, 0, 0, 0x10000)),         # distance wrapped to 0
            (ap.encode_lev_ebike, (4, 0, 0, 0)),               # charger state
            (ap.encode_lev_ebike, (0, 3, 0, 0)),               # walk assist reserved
            (ap.encode_lev_ebike, (0, 0, -32767, 0)),          # the 0x8001 sentinel
            (ap.encode_lev_ebike, (0, 0, -32766, 0)),          # the 0x8002 sentinel
            (ap.encode_lev_ebike, (0, 0, 0x8000, 0)),
            (ap.encode_lev_ebike, (0, 0, 0, 0x10000)),
        ]
        for fn, args in bad:
            with self.subTest(fn=fn.__name__, args=args), self.assertRaises(ValueError):
                fn(*args)
        # The edges stay legal: assist unknown, travel mode unset, full ranges.
        ap.encode_lev_page3(100, True, 0x3F, 0x1F, 0xFF, ap.LEV_ASSIST_PCT_UNKNOWN, 0)
        ap.encode_lev_display(0, ap.LEV_TRAVEL_MODE_UNSET, 0x03FF, 0xFFFF)
        ap.encode_lev_page4(0xFFF, 0xFFF, 0xFF, 0xFFFF)

    def test_travel_mode_table_6_1(self):
        self.assertEqual(ap.lev_mode_group(2, 2), 0)   # section 6.1.2: "low"
        self.assertEqual(ap.lev_mode_group(2, 4), 1)
        self.assertEqual([ap.lev_mode_group(4, m) for m in range(1, 8)],
                         [0, 1, 1, 2, 2, 3, 3])
        with self.assertRaises(ValueError):
            ap.lev_mode_group(3, 0)


class TestTrackerPages(unittest.TestCase):
    """ANT+ Tracker"""

    def test_location_1_bit_placement(self):
        raw = ap.encode_trk_location_1(asset_index=3, distance_m=1500,
                                       bearing_brad=128,
                                       status=ap.TRK_STATUS_LOW_BATTERY
                                       | ap.TRK_SITUATION_DOG_MOVING,
                                       latitude_semi=0x1A6CFB08)
        self.assertEqual(raw[0], 0x01)
        self.assertEqual(raw[1] & 0x1F, 3)
        self.assertEqual(raw[1] & 0xE0, 0xE0, "reserved top 3 bits are 0x7")
        self.assertEqual(raw[2] | (raw[3] << 8), 1500)
        self.assertEqual(raw[4], 128)
        self.assertEqual(raw[5], ap.TRK_STATUS_LOW_BATTERY | 1)
        # Latitude's LOW 16 bits only.
        self.assertEqual(raw[6] | (raw[7] << 8), 0xFB08)

    def test_location_split_across_two_pages(self):
        """Page 1 alone is a QUARTER of a position report, not half of one."""
        lat = 0x1A6CFB08
        lon = -1424586524 & 0xFFFFFFFF   # 0xAB1688E4, the spec's own example
        p1 = ap.encode_trk_location_1(0, 0, 0, 0, lat)
        p2 = ap.encode_trk_location_2(0, lat, -1424586524)

        loc1 = ap.decode_trk_location_1(p1)
        loc2 = ap.decode_trk_location_2(p2)
        self.assertEqual(ap.trk_combine_latitude(loc1, loc2), lat)
        self.assertEqual(loc2["longitude_semi"], -1424586524)
        self.assertEqual(p2[4] | (p2[5] << 8) | (p2[6] << 16) | (p2[7] << 24),
                         lon)

    def test_semicircle_conversion_round_trips(self):
        # Not pinned to the document's own worked-example decimals: the PDF
        # extraction of those particular figures does not reproduce exactly,
        # and a round trip through the formula is what the wire actually
        # needs to satisfy - encode then decode recovers the angle to the
        # field's own resolution (2^-31 of 180 degrees, well under 1e-6).
        for degrees in (-119.407462, 37.16148287, 0.0, 179.999999, -180.0):
            semi = ap.trk_degrees_to_semicircles(degrees)
            self.assertAlmostEqual(ap.trk_semicircles_to_degrees(semi),
                                   degrees, places=5)

    def test_bradian_conversion_matches_the_spec_example(self):
        # Equation 5's worked example: 60 degrees rounds to 0x2B bradians.
        self.assertEqual(ap.trk_degrees_to_bradians(60.0), 0x2B)
        # The inverse (equation 6) is only accurate to the field's own
        # resolution - 360/256 = 1.40625 degrees per count - which is why
        # 0x2B decodes to 60.46875 deg and not exactly 60.
        self.assertAlmostEqual(ap.trk_bradians_to_degrees(0x2B), 60.0,
                               delta=360.0 / ap.TRK_BRADIANS_PER_360DEG)

    def test_no_assets_page(self):
        raw = ap.encode_trk_no_assets()
        self.assertEqual(raw[0], 0x03)
        self.assertEqual(raw[1:], bytes([ap.INVALID_U8] * 7))

    def test_identity_pages_split_the_name(self):
        name = b"BuddyMax"    # 8 chars: first 5 on page 16, last 3 on page 17
        p1 = ap.encode_trk_ident_1(asset_index=5, colour=0b11100000, name=name)
        p2 = ap.encode_trk_ident_2(asset_index=5,
                                   asset_type=ap.TRK_ASSET_TYPE_DOG, name=name)
        self.assertEqual(p1[0], 0x10)
        self.assertEqual(p2[0], 0x11)
        got1 = ap.decode_trk_ident_1(p1)
        got2 = ap.decode_trk_ident_2(p2)
        self.assertEqual(got1["name_lo"], b"Buddy")
        self.assertEqual(got2["name_hi"], b"Max\x00\x00")
        self.assertEqual(got2["asset_type"], ap.TRK_ASSET_TYPE_DOG)

    def test_asset_index_out_of_range_is_refused(self):
        with self.assertRaises(ValueError):
            ap.encode_trk_location_1(32, 0, 0, 0, 0)

    def test_disconnect_page(self):
        raw = ap.encode_trk_disconnect()
        self.assertEqual(raw[0], 0x20)
        self.assertEqual(raw[1:], bytes([ap.INVALID_U8] * 7))

    def test_period_and_device_type(self):
        self.assertEqual(ap.TRK_DEVICE_TYPE, 0x29)
        self.assertEqual(ap.TRK_PERIOD, 2048)


class TestControlsPages(unittest.TestCase):
    """ANT+ Controls 0x10, against Rev 2.0 tables 9-1, 9-2, 9-8, 9-9."""

    def test_av_command_bit_placement(self):
        raw = ap.encode_ctrl_av(serial_number=0x1234, sequence=7, av=True,
                                command=ap.CTRL_AV_CMD_PLAY,
                                volume_percent=50)
        self.assertEqual(raw[0], 0x10)
        self.assertEqual(raw[1] | (raw[2] << 8), 0x1234)
        self.assertEqual(raw[3], 7)
        self.assertEqual(raw[4], ap.INVALID_U8)
        self.assertEqual(raw[5], ap.INVALID_U8)
        self.assertEqual(raw[6], 50)
        self.assertEqual(raw[7] & 0x80, 0x80, "video flag")
        self.assertEqual(raw[7] & 0x7F, ap.CTRL_AV_CMD_PLAY)

    def test_av_command_round_trip(self):
        raw = ap.encode_ctrl_av(0xFFFF, 0, av=False,
                                command=ap.CTRL_AV_CMD_VOLUME_UP,
                                volume_percent=ap.CTRL_AV_VOLUME_DEFAULT)
        got = ap.decode_ctrl_av(raw)
        self.assertFalse(got["av"])
        self.assertEqual(got["command"], ap.CTRL_AV_CMD_VOLUME_UP)
        self.assertEqual(got["serial_number"], ap.CTRL_SERIAL_UNKNOWN)
        self.assertEqual(got["volume_percent"], ap.CTRL_AV_VOLUME_DEFAULT)

    def test_generic_command_is_sixteen_bits(self):
        """Table 9-9's length column says 1 byte; table 9-8's range (0..65535)
        is what this project trusts, per the module's own note."""
        raw = ap.encode_ctrl_generic(1, 2, sequence=9,
                                     command=ap.CTRL_GENERIC_CUSTOM_MIN)
        self.assertEqual(raw[6] | (raw[7] << 8), ap.CTRL_GENERIC_CUSTOM_MIN)
        got = ap.decode_ctrl_generic(raw)
        self.assertEqual(got["command"], ap.CTRL_GENERIC_CUSTOM_MIN)
        self.assertEqual(got["slave_serial"], 1)
        self.assertEqual(got["slave_manufacturer_id"], 2)
        self.assertEqual(got["sequence"], 9)

    def test_generic_command_reserved_range_is_refused(self):
        with self.assertRaises(ValueError):
            ap.encode_ctrl_generic(0, 0, 0, command=5)      # 5..31 reserved
        with self.assertRaises(ValueError):
            ap.encode_ctrl_generic(0, 0, 0, command=1000)   # 37..32767 reserved

    def test_no_command_is_encodable_and_named(self):
        raw = ap.encode_ctrl_generic(1, 2, sequence=9,
                                     command=ap.CTRL_GENERIC_NO_COMMAND)
        self.assertEqual(ap.decode_ctrl_generic(raw)["command"], 0xFFFF)

    def test_av_command_number_is_seven_bits(self):
        with self.assertRaises(ValueError):
            ap.encode_ctrl_av(0, 0, av=False, command=0x80)

    def test_period_and_device_type(self):
        self.assertEqual(ap.CTRL_DEVICE_TYPE, 0x10)
        self.assertEqual(ap.CTRL_PERIOD, 8192)


class TestFitnessEquipmentPages(unittest.TestCase):
    """FE-C 0x11, the treadmill half.

    The cases here are the ones with a wrong reading that produces a legal
    number: the -200.00 % grade bias, grade's 0xFFFF against incline's 0x7FFF,
    the state nibble inside a nibble, and page 71's echo keeping the command's
    own byte offsets.
    """

    def test_grade_bias_at_all_three_landmarks(self):
        self.assertEqual(ap.fec_grade_centi_pct(0x0000), -20000)
        self.assertEqual(ap.fec_grade_centi_pct(0x4E20), 0)
        self.assertEqual(ap.fec_grade_centi_pct(0x9C40), 20000)
        self.assertEqual(ap.fec_grade_centi_pct(0x4F4C), 300)

    def test_grade_sentinel_is_distinguishable_from_flat(self):
        # None, not 0: "the controller said flat" and "the controller said
        # nothing" are the same instruction to the machine and different facts
        # about the link.
        self.assertIsNone(ap.fec_grade_centi_pct(ap.FEC_GRADE_INVALID))
        self.assertEqual(ap.fec_grade_centi_pct(ap.FEC_GRADE_ZERO_RAW), 0)

    def test_grade_raw_clamps_rather_than_wraps(self):
        self.assertEqual(ap.fec_grade_raw(0), 20000)
        self.assertEqual(ap.fec_grade_raw(25000), 40000)
        self.assertEqual(ap.fec_grade_raw(-25000), 0)

    def test_general_page_round_trip(self):
        raw = ap.encode_fec_general(ap.FEC_TYPE_TREADMILL, elapsed_time_qs=40,
                                    distance_m=100, speed_mm_s=3000,
                                    heart_rate=150,
                                    state=ap.FEC_STATE_IN_USE,
                                    hr_source=ap.FEC_HR_SRC_ANTPLUS)
        self.assertEqual(len(raw), 8)
        self.assertEqual(raw[4:6], b"\xb8\x0b")
        self.assertEqual(raw[7], 0x35)
        got = ap.decode_fec_general(raw)
        self.assertEqual(got["equipment_type"], ap.FEC_TYPE_TREADMILL)
        self.assertEqual(got["speed_mm_s"], 3000)
        self.assertEqual(got["state"], ap.FEC_STATE_IN_USE)
        self.assertTrue(got["distance_valid"])
        self.assertEqual(got["hr_source"], ap.FEC_HR_SRC_ANTPLUS)

    def test_distance_has_an_enable_bit_and_not_a_sentinel(self):
        raw = ap.encode_fec_general(ap.FEC_TYPE_TREADMILL, 0, distance_m=255,
                                    speed_mm_s=None, heart_rate=None,
                                    state=ap.FEC_STATE_READY,
                                    distance_enabled=False)
        # Byte 3 goes out unchanged: 255 m is a real distance (section
        # 8.5.2.3), and zeroing it would be inventing a sentinel.
        self.assertEqual(raw[3], 255)
        got = ap.decode_fec_general(raw)
        self.assertFalse(got["distance_valid"])
        self.assertEqual(got["distance_m"], 255)
        self.assertFalse(got["speed_valid"])
        self.assertFalse(got["heart_rate_valid"])

    def test_lap_toggle_does_not_leak_into_the_state(self):
        raw = ap.encode_fec_general(ap.FEC_TYPE_TREADMILL, 0, 0, None, None,
                                    state=ap.FEC_STATE_IN_USE,
                                    lap_toggle=True)
        self.assertEqual((raw[7] >> 4) & 0x0F, 0x0B)
        got = ap.decode_fec_general(raw)
        self.assertEqual(got["state"], ap.FEC_STATE_IN_USE)
        self.assertTrue(got["lap_toggle"])

    def test_incline_sentinel_is_not_grades(self):
        raw = ap.encode_fec_settings(None, None, None, ap.FEC_STATE_READY)
        self.assertEqual(raw[4:6], b"\xff\x7f")
        self.assertIsNone(ap.decode_fec_settings(raw)["incline_centi_pct"])

        # 0xFFFF in the incline field is a real -0.01 %, not "absent" - which
        # is the reading a grade habit gets wrong.
        raw = bytearray(raw)
        raw[4] = 0xFF
        raw[5] = 0xFF
        self.assertEqual(ap.decode_fec_settings(bytes(raw))["incline_centi_pct"],
                         -1)

    def test_incline_round_trips_both_signs(self):
        for centi in (0, 300, -250, 10000, -10000):
            raw = ap.encode_fec_settings(120, centi, None,
                                         ap.FEC_STATE_IN_USE)
            got = ap.decode_fec_settings(raw)
            self.assertEqual(got["incline_centi_pct"], centi)
            self.assertEqual(got["cycle_length_cm"], 120)
        with self.assertRaises(ValueError):
            ap.encode_fec_settings(None, 10001, None, ap.FEC_STATE_IN_USE)

    def test_treadmill_page_round_trip(self):
        raw = ap.encode_fec_treadmill(85, neg_vertical_dm=12,
                                      pos_vertical_dm=47,
                                      state=ap.FEC_STATE_IN_USE,
                                      capabilities=ap.FEC_TREADMILL_CAP_POS_VERTICAL)
        self.assertEqual(raw[1:4], b"\xff\xff\xff")
        got = ap.decode_fec_treadmill(raw)
        self.assertEqual(got["cadence_strides_min"], 85)
        self.assertEqual(got["pos_vertical_dm"], 47)
        self.assertEqual(got["capabilities"],
                         ap.FEC_TREADMILL_CAP_POS_VERTICAL)

        # 0xFF is the sentinel and 0 is a standing runner.
        raw = ap.encode_fec_treadmill(None, 0, 0, ap.FEC_STATE_READY)
        self.assertIsNone(ap.decode_fec_treadmill(raw)["cadence_strides_min"])
        raw = ap.encode_fec_treadmill(0, 0, 0, ap.FEC_STATE_READY)
        self.assertEqual(ap.decode_fec_treadmill(raw)["cadence_strides_min"], 0)

    def test_capabilities_bit_2_is_simulation_mode(self):
        raw = ap.encode_fec_capabilities(None, ap.FEC_CAP_SIMULATION)
        self.assertEqual(raw[5:7], b"\xff\xff")
        self.assertEqual(raw[7], 0x04)
        got = ap.decode_fec_capabilities(raw)
        self.assertIsNone(got["max_resistance_n"])
        self.assertTrue(got["capabilities"] & ap.FEC_CAP_SIMULATION)

    def test_command_status_echo_keeps_the_commands_byte_positions(self):
        command = ap.encode_fec_track_resistance(300)
        raw = ap.encode_fec_cmd_status(ap.PAGE_FEC_TRACK_RESISTANCE, 7,
                                       ap.FEC_CMD_STATUS_PASS, command[4:8])
        # The grade sat at bytes 5..6 of the command and comes back at bytes
        # 5..6 of the status. Re-packing it to 4..5 is the mistake.
        self.assertEqual(raw[5:7], command[5:7])
        got = ap.decode_fec_cmd_status(raw)
        self.assertEqual(got["sequence"], 7)
        self.assertEqual(got["status"], ap.FEC_CMD_STATUS_PASS)
        with self.assertRaises(ValueError):
            ap.encode_fec_cmd_status(0, 0, 0, b"\x00")

    def test_track_resistance_round_trip_and_byte_7(self):
        raw = ap.encode_fec_track_resistance(300, rolling_resistance=0x41)
        self.assertEqual(raw[5:7], b"\x4c\x4f")
        got = ap.decode_fec_track_resistance(raw)
        self.assertEqual(got["grade_centi_pct"], 300)
        # Decoded, and a treadmill must simply not act on it (section 8.8.4.2).
        self.assertEqual(got["rolling_resistance"], 0x41)

        raw = ap.encode_fec_track_resistance(None)
        self.assertEqual(raw[5:7], b"\xff\xff")
        self.assertIsNone(ap.decode_fec_track_resistance(raw)["grade_centi_pct"])

    def test_wind_speed_is_biased_by_127(self):
        raw = ap.encode_fec_wind_resistance(0x33, 0, 0x64)
        self.assertEqual(raw[6], 127, "127 on the wire is a still day")
        got = ap.decode_fec_wind_resistance(raw)
        self.assertEqual(got["wind_speed_kph"], 0)
        raw = ap.encode_fec_wind_resistance(None, -127, None)
        self.assertEqual(raw[6], 0)
        self.assertEqual(ap.decode_fec_wind_resistance(raw)["wind_speed_kph"],
                         -127)
        with self.assertRaises(ValueError):
            ap.encode_fec_wind_resistance(None, 128, None)

    def test_the_remaining_control_pages(self):
        raw = ap.encode_fec_basic_resistance(40)
        self.assertEqual(
            ap.decode_fec_basic_resistance(raw)["resistance_half_pct"], 40)

        raw = ap.encode_fec_target_power(800)
        self.assertEqual(raw[6:8], b"\x20\x03")
        self.assertEqual(ap.decode_fec_target_power(raw)["power_quarter_w"],
                         800)

        raw = ap.encode_fec_user_config(7500)
        got = ap.decode_fec_user_config(raw)
        self.assertEqual(got["user_weight_10g"], 7500)
        self.assertIsNone(
            ap.decode_fec_user_config(ap.encode_fec_user_config(None))
            ["user_weight_10g"])

        raw = ap.encode_fec_request(ap.PAGE_FEC_CAPABILITIES, tx_count=2)
        got = ap.decode_fec_request(raw)
        self.assertEqual(got["requested_page"], ap.PAGE_FEC_CAPABILITIES)
        self.assertEqual(got["tx_count"], 2)
        self.assertFalse(got["acknowledged"])
        raw = ap.encode_fec_request(ap.PAGE_FEC_CMD_STATUS, tx_count=0,
                                    acknowledged=True)
        self.assertTrue(ap.decode_fec_request(raw)["acknowledged"])
        with self.assertRaises(ValueError):
            ap.encode_fec_request(0x10, tx_count=0x80)

    def test_command_status_and_state_names(self):
        # decode_pcap.py and ant_fec_control.py print these names; a status
        # code without one would print as a bare number.
        for code in (ap.FEC_CMD_STATUS_PASS, ap.FEC_CMD_STATUS_FAIL,
                     ap.FEC_CMD_STATUS_NOT_SUPPORTED, ap.FEC_CMD_STATUS_REJECTED,
                     ap.FEC_CMD_STATUS_PENDING, ap.FEC_CMD_STATUS_UNINITIALISED):
            self.assertIn(code, ap.FEC_CMD_STATUS_NAMES)
        self.assertEqual(ap.FEC_CMD_STATUS_NAMES[ap.FEC_CMD_STATUS_REJECTED],
                         "REJECTED")
        self.assertEqual(ap.FEC_STATE_NAMES[ap.FEC_STATE_IN_USE], "IN_USE")
        raw = ap.encode_fec_cmd_status(ap.PAGE_FEC_TARGET_POWER, 3,
                                       ap.FEC_CMD_STATUS_REJECTED,
                                       ap.encode_fec_target_power(1000)[4:8])
        got = ap.decode(raw, ap.FEC_DEVICE_TYPE)
        self.assertEqual(got["last_command"], ap.PAGE_FEC_TARGET_POWER)
        self.assertEqual(ap.FEC_CMD_STATUS_NAMES[got["status"]], "REJECTED")

    def test_control_pages_round_trip_through_decode(self):
        # Through decode(), as decode_pcap.py calls it, not the per-page
        # decoders: the device-type dispatch is part of what is tested.
        raw = ap.encode_fec_track_resistance(235, rolling_resistance=80)
        got = ap.decode(raw, ap.FEC_DEVICE_TYPE)
        self.assertEqual(got["grade_centi_pct"], 235)
        self.assertEqual(got["rolling_resistance"], 80)
        got = ap.decode(ap.encode_fec_target_power(1001), ap.FEC_DEVICE_TYPE)
        self.assertEqual(got["power_quarter_w"], 1001)
        got = ap.decode(ap.encode_fec_general(ap.FEC_TYPE_TRAINER, 40, 100,
                                              8333, 150, ap.FEC_STATE_IN_USE,
                                              hr_source=ap.FEC_HR_SRC_ANTPLUS),
                        ap.FEC_DEVICE_TYPE)
        self.assertEqual(got["equipment_type"], ap.FEC_TYPE_TRAINER)
        self.assertEqual(got["speed_mm_s"], 8333)
        self.assertEqual(got["heart_rate"], 150)
        self.assertEqual(got["state"], ap.FEC_STATE_IN_USE)

    # Page 25, hand-packed: 0x5A3 W (1443) split across the nibble boundary
    # under trainer status 0x9, event 7, 90 rpm, accumulated 0x1234 W, flags
    # 0x2 and state IN_USE. Byte 6 is 0x95: status high, power's top nibble low.
    TRAINER = bytes([0x19, 0x07, 0x5A, 0x34, 0x12, 0xA3, 0x95, 0x32])

    def test_trainer_page_splits_power_across_the_nibble_boundary(self):
        got = ap.decode_fec_trainer(self.TRAINER)
        self.assertEqual(got["inst_power"], 0x5A3)
        self.assertTrue(got["power_valid"])
        self.assertEqual(got["trainer_status"], 0x9)
        self.assertEqual(got["event_count"], 7)
        self.assertEqual(got["cadence"], 90)
        # Bytes 3..4, one earlier than bicycle power page 0x10's 4..5.
        self.assertEqual(got["acc_power"], 0x1234)
        self.assertEqual(got["flags"], 0x2)
        self.assertEqual(got["state"], ap.FEC_STATE_IN_USE)
        self.assertFalse(got["lap_toggle"])

    def test_trainer_page_sentinels(self):
        raw = bytearray(self.TRAINER)
        raw[2] = ap.INVALID_U8
        raw[5] = 0xFF
        raw[6] = 0x9F   # status kept; power's top nibble all ones
        got = ap.decode_fec_trainer(bytes(raw))
        self.assertIsNone(got["cadence"])
        self.assertEqual(got["inst_power"], ap.FEC_INVALID_INST_POWER)
        self.assertFalse(got["power_valid"])
        self.assertEqual(got["trainer_status"], 0x9)

    def test_trainer_page_routes_by_device_type(self):
        # 0x19 on FE-C is page 25; nothing else in this file claims it, so
        # a missing registration would come back raw rather than wrong.
        got = ap.decode(self.TRAINER, ap.FEC_DEVICE_TYPE)
        self.assertEqual(got["inst_power"], 0x5A3)
        self.assertNotIn("raw", got)

    def test_period_and_device_type(self):
        self.assertEqual(ap.FEC_DEVICE_TYPE, 0x11)
        self.assertEqual(ap.FEC_PERIOD, 8192)
        self.assertEqual(ap.FEC_PERIODS, (8192,))


class TestStrideBasedSpeedAndDistancePages(unittest.TestCase):
    """SDM 0x7C. Four things here are the reverse of every other profile."""

    def test_the_period_is_8134_and_not_a_neighbours(self):
        # Trap 1: 8070 is heart rate and 8192 is FE-C. A channel told either
        # never opens, and nothing names the period as the reason.
        self.assertEqual(ap.SDM_PERIOD, 8134)
        self.assertNotEqual(ap.SDM_PERIOD, ap.HRM_PERIOD)
        self.assertNotEqual(ap.SDM_PERIOD, ap.FEC_PERIOD)
        self.assertEqual(ap.SDM_DEVICE_TYPE, 0x7C)

    def test_page_16_decimal_and_page_22_decimal_do_not_swap(self):
        # Trap 3: the same two digits in the other base.
        self.assertEqual(ap.PAGE_SDM_SUMMARY, 0x10)
        self.assertEqual(ap.PAGE_SDM_CAPABILITIES, 0x16)

    def test_status_byte_is_four_masked_two_bit_fields(self):
        status = ap.sdm_status(ap.SDM_LOC_OTHER, ap.SDM_BATTERY_NEW,
                               ap.SDM_HEALTH_OK, ap.SDM_USE_ACTIVE)
        self.assertEqual(status, 0x81)
        got = ap.sdm_status_split(status)
        self.assertEqual(got["location"], ap.SDM_LOC_OTHER)
        self.assertEqual(got["use_state"], ap.SDM_USE_ACTIVE)
        # An out-of-range field must not bleed into its neighbour.
        self.assertEqual(ap.sdm_status(0xFF, 0, 0, 0), 0xC0)

    def test_speed_splits_into_a_nibble_and_a_256th(self):
        self.assertEqual(ap.sdm_speed_split(3000), (3, 0))
        self.assertEqual(ap.sdm_speed_split(3500), (3, 128))
        with self.assertRaises(ValueError):
            ap.sdm_speed_split(ap.SDM_SPEED_MAX_MM_S + 1)
        for mm in range(0, 6000, 137):
            back = ap.sdm_speed_mm_s(*ap.sdm_speed_split(mm))
            self.assertLessEqual(back, mm)
            self.assertLessEqual(mm - back, 4)

    def test_default_page_byte_4_is_two_nibbles(self):
        raw = ap.encode_sdm_default(time_frac_200=100, time_s=42,
                                    distance_m=200, distance_frac_16=8,
                                    speed_int_mps=3, speed_frac_256=128,
                                    strides=77, latency_32=4)
        # 8 << 4 | 3 = 0x83. Swapping the nibbles reads 0.1875 m and 8 m/s.
        self.assertEqual(raw[4], 0x83)
        got = ap.decode_sdm_default(raw)
        self.assertEqual(got["distance_frac_16"], 8)
        self.assertEqual(got["speed_int_mps"], 3)
        self.assertEqual(got["strides"], 77)
        with self.assertRaises(ValueError):
            ap.encode_sdm_default(0, 0, 0, 16, 3, 0, 0, 0)
        with self.assertRaises(ValueError):
            ap.encode_sdm_default(0, 0, 0, 8, 16, 0, 0, 0)

    def test_reserved_bytes_are_all_ones_unused_fields_zero(self):
        # Trap 2 has two halves: reserved bytes are 0xFF (Rev 1.6 Tables 8
        # and 9), an unused measurement is 0x00 - never the sentinel.
        raw = ap.encode_sdm_supplementary(ap.PAGE_SDM_BASE, 85, 0, 3, 0, 0x81)
        self.assertEqual(raw[1], 0xFF)
        self.assertEqual(raw[2], 0xFF)
        self.assertEqual(raw[6], 0xFF)
        self.assertEqual(raw[4] >> 4, 0)
        self.assertEqual(raw[5], 0x00)
        cal = ap.encode_sdm_supplementary(ap.PAGE_SDM_CALORIES, 85, 0, 3, 0,
                                          0x81, calories=7)
        self.assertEqual(cal[1:3], b"\xff\xff")

    def test_pages_2_and_3_differ_in_exactly_one_byte(self):
        base = ap.encode_sdm_supplementary(ap.PAGE_SDM_BASE, 85, 8, 3, 64,
                                           0x81, calories=123)
        cal = ap.encode_sdm_supplementary(ap.PAGE_SDM_CALORIES, 85, 8, 3, 64,
                                          0x81, calories=123)
        self.assertEqual(base[1:6], cal[1:6])
        self.assertEqual(base[7], cal[7])
        self.assertEqual(base[6], 0xFF)  # reserved on page 2
        self.assertEqual(cal[6], 123)
        self.assertEqual(ap.decode_sdm_supplementary(cal)["calories"], 123)
        self.assertEqual(ap.decode_sdm_supplementary(base)["calories"], 0)
        with self.assertRaises(ValueError):
            ap.encode_sdm_supplementary(ap.PAGE_SDM_DEFAULT, 0, 0, 0, 0, 0)

    def test_summary_page_is_wider_than_page_1s_accumulators(self):
        raw = ap.encode_sdm_summary(0x123456, 0x89ABCDEF)
        self.assertEqual(raw[1:4], b"\x56\x34\x12")
        self.assertEqual(raw[4:8], b"\xef\xcd\xab\x89")
        got = ap.decode_sdm_summary(raw)
        self.assertEqual(got["strides"], 0x123456)
        self.assertEqual(got["distance_256"], 0x89ABCDEF)
        with self.assertRaises(ValueError):
            ap.encode_sdm_summary(0x1000000, 0)

    def test_capabilities_page_is_the_validity_convention(self):
        raw = ap.encode_sdm_capabilities(ap.SDM_CAP_TIME | ap.SDM_CAP_DISTANCE |
                                         ap.SDM_CAP_SPEED | ap.SDM_CAP_CADENCE)
        self.assertEqual(raw[1], 0x17)
        self.assertEqual(raw[2:8], b"\xff" * 6)  # Table 11
        self.assertEqual(ap.decode_sdm_capabilities(raw)["flags"], 0x17)


class TestCommonPages(unittest.TestCase):
    def test_page_80_round_trip(self):
        raw = ap.encode_common_80(hw_revision=1, manufacturer_id=255,
                                  model_number=4660)
        got = ap.decode_common_80(raw)
        self.assertEqual(got["page"], ap.PAGE_COMMON_MANUFACTURER)
        self.assertEqual(got["hw_revision"], 1)
        self.assertEqual(got["manufacturer_id"], 255)
        self.assertEqual(got["model_number"], 4660)
        self.assertEqual(raw[1:3], b"\xff\xff")

    def test_page_81_round_trip(self):
        raw = ap.encode_common_81(sw_revision_main=3, serial_number=0x12345678)
        got = ap.decode_common_81(raw)
        self.assertEqual(got["page"], ap.PAGE_COMMON_PRODUCT)
        self.assertEqual(got["sw_revision_main"], 3)
        self.assertEqual(got["serial_number"], 0x12345678)
        self.assertIsNone(got["sw_revision_supplemental"])

    def test_page_81_serial_is_little_endian(self):
        raw = ap.encode_common_81(0, 0x12345678)
        self.assertEqual(raw[4:8], b"\x78\x56\x34\x12")

    def test_page_82_round_trip(self):
        raw = ap.encode_common_82(fractional_voltage=128, coarse_voltage=3,
                                  status=3, operating_time=0x0102FF)
        got = ap.decode_common_82(raw)
        self.assertEqual(got["page"], ap.PAGE_COMMON_BATTERY)
        self.assertEqual(got["operating_time"], 0x0102FF)
        self.assertEqual(got["coarse_voltage"], 3)
        self.assertEqual(got["status"], 3)
        self.assertAlmostEqual(got["voltage"], 3.5)
        # Table 6-13: one battery leaves the identifier unused (0xFF), not
        # 0x00, which reads as zero batteries.
        self.assertEqual(raw[2], 0xFF)
        self.assertIsNone(got["battery_count"])
        self.assertIsNone(got["battery_index"])

    def test_page_82_battery_identifier_nibbles(self):
        self.assertEqual(ap.battery_identifier(), 0xFF)
        self.assertEqual(ap.battery_identifier(2, 1), 0x12)
        raw = ap.encode_common_82(0, 3, 2, battery_id=ap.battery_identifier(2, 1))
        got = ap.decode_common_82(raw)
        self.assertEqual(got["battery_count"], 2)
        self.assertEqual(got["battery_index"], 1)
        with self.assertRaises(ValueError):
            ap.battery_identifier(16, 0)


class TestCommonPage84(unittest.TestCase):
    """Page 84, Subfield Data - decode only, so no round trip to lean on.

    Every other page in this file is tested by encoding and decoding it back,
    which proves the two halves agree and nothing else. That is a
    stronger test than a round trip, not a weaker one - a round trip through
    two wrong halves passes.
    """

    # ANT Message Payload = [54][FF][01][03][6B][0A][EA][19]
    GOLDEN = bytes.fromhex("54FF01036B0AEA19")

    def test_the_spec_worked_example(self):
        got = ap.decode_common_84(self.GOLDEN)
        self.assertEqual(got["page"], ap.PAGE_COMMON_SUBFIELD)

        first, second = got["slots"]

        # "The first subfield of this data page communicates temperature and
        # the value given in this message is 26.67 C."
        self.assertEqual(first["subpage"], ap.SUBPAGE_TEMPERATURE)
        self.assertEqual(first["name"], "temperature")
        self.assertEqual(first["raw"], 0x0A6B)   # 2667 centi-degC
        self.assertAlmostEqual(first["value"], 26.67)

        # "The second subfield ... communicates percent humidity. The value of
        # the humidity field is 66.34%."
        self.assertEqual(second["subpage"], ap.SUBPAGE_HUMIDITY)
        self.assertEqual(second["name"], "humidity")
        self.assertEqual(second["raw"], 0x19EA)  # 6634 centi-percent
        self.assertAlmostEqual(second["value"], 66.34)

    def test_data_fields_are_little_endian(self):
        # The whole page hangs off this: 6B 0A read big-endian is 27402
        # centi-degC, i.e. 274 C, which is a plausible-looking number for an
        # oven and not for weather.
        got = ap.decode_common_84(self.GOLDEN)
        self.assertEqual(got["slots"][0]["raw"], 0x0A6B)
        self.assertNotEqual(got["slots"][0]["raw"], 0x6B0A)

    def test_invalid_sentinel_on_either_slot(self):
        # Table 6-16: a subpage byte of 0xFF means the slot carries nothing.
        # Declining it is a normal answer, so the OTHER slot still decodes.
        payload = bytes([0x54, 0xFF, 0xFF, 0x03, 0x00, 0x00, 0xEA, 0x19])
        first, second = ap.decode_common_84(payload)["slots"]
        self.assertEqual(first["subpage"], ap.SUBPAGE_INVALID)
        self.assertIsNone(first["name"])
        self.assertIsNone(first["value"])
        self.assertAlmostEqual(second["value"], 66.34)

        payload = bytes([0x54, 0xFF, 0x01, 0xFF, 0x6B, 0x0A, 0x00, 0x00])
        first, second = ap.decode_common_84(payload)["slots"]
        self.assertAlmostEqual(first["value"], 26.67)
        self.assertEqual(second["subpage"], ap.SUBPAGE_INVALID)
        self.assertIsNone(second["value"])

    def test_reserved_subpage_is_declined_not_an_error(self):
        # 9-254 are "Reserved for future use" (Table 6-17). A sensor sending
        # one is behaving; the decoder hands the number back untouched.
        payload = bytes([0x54, 0xFF, 0x09, 0x03, 0x34, 0x12, 0xEA, 0x19])
        first, second = ap.decode_common_84(payload)["slots"]
        self.assertEqual(first["subpage"], 9)
        self.assertIsNone(first["name"])
        self.assertIsNone(first["value"])
        self.assertEqual(first["raw"], 0x1234)
        self.assertAlmostEqual(second["value"], 66.34)

    def test_temperature_subpages_are_twos_complement(self):
        # Subpages 1, 7 and 8 are signed; everything else in Table 6-17 is
        # not. Unsigned here would publish -5.00 C as +650.31 C.
        for subpage in (ap.SUBPAGE_TEMPERATURE, ap.SUBPAGE_TEMP_MIN,
                        ap.SUBPAGE_TEMP_MAX):
            with self.subTest(subpage=subpage):
                payload = bytes([0x54, 0xFF, subpage, 0xFF,
                                 0x0C, 0xFE, 0x00, 0x00])
                got = ap.decode_common_84(payload)["slots"][0]
                self.assertEqual(got["raw"], 0xFE0C)
                self.assertAlmostEqual(got["value"], -5.00)

    def test_subpage_7_and_8_are_named_not_described(self):
        # Table 6-17 transposes the two descriptions: 7 is NAMED "Minimum
        # Operating Temperature" and DESCRIBED as the maximum recorded
        # temperature, 8 the mirror image. The names are self-consistent and
        # are what this decoder follows. Pinned so a future reader who finds
        # the descriptions first cannot quietly swap them back.
        self.assertEqual(ap._SUBPAGE_NAMES[ap.SUBPAGE_TEMP_MIN], "temp_min")
        self.assertEqual(ap._SUBPAGE_NAMES[ap.SUBPAGE_TEMP_MAX], "temp_max")

    def test_unsigned_subpages_use_the_full_u16_range(self):
        # Table 6-17's stated maxima: 655.35 kPa, 655.35 km/h, 65535 cycles.
        for subpage, expect in ((ap.SUBPAGE_PRESSURE, 655.35),
                                (ap.SUBPAGE_WIND_SPEED, 655.35),
                                (ap.SUBPAGE_CHARGE_CYCLES, 65535)):
            with self.subTest(subpage=subpage):
                payload = bytes([0x54, 0xFF, subpage, 0xFF,
                                 0xFF, 0xFF, 0x00, 0x00])
                got = ap.decode_common_84(payload)["slots"][0]
                self.assertAlmostEqual(got["value"], expect)

    def test_wind_direction_scale_is_0_05_degrees(self):
        # Table 6-17's own maximum: 7199 steps = 359.95 degrees. The row that
        # prints "Wind Direction LSB" twice, where the second is plainly the
        # MSB - read as an ordinary little-endian u16, like every other
        # subpage in the table.
        payload = bytes([0x54, 0xFF, ap.SUBPAGE_WIND_DIRECTION, 0xFF,
                         0x1F, 0x1C, 0x00, 0x00])
        got = ap.decode_common_84(payload)["slots"][0]
        self.assertEqual(got["raw"], 7199)
        self.assertAlmostEqual(got["value"], 359.95)


class TestDispatch(unittest.TestCase):
    def test_every_page_decodes_through_the_dispatcher(self):
        cases = [
            (ap.encode_power_std(1, 80, 100, 100), ap.PAGE_POWER_STANDARD),
            (ap.encode_power_torque(ap.PAGE_POWER_WHEEL_TORQUE, 1, 1, 80,
                                    100, 100), ap.PAGE_POWER_WHEEL_TORQUE),
            (ap.encode_power_torque(ap.PAGE_POWER_CRANK_TORQUE, 1, 1, 80,
                                    100, 100), ap.PAGE_POWER_CRANK_TORQUE),
            (ap.encode_power_torque_freq(1, 100, 1, 1),
             ap.PAGE_POWER_TORQUE_FREQ),
            (ap.encode_common_80(1, 2, 3), ap.PAGE_COMMON_MANUFACTURER),
            (ap.encode_common_81(1, 2), ap.PAGE_COMMON_PRODUCT),
            (ap.encode_common_82(0, 3, 3), ap.PAGE_COMMON_BATTERY),
            # Page 84 has no encoder (see decode_common_84), so it enters the
            # dispatcher as the section 6.13.1 payload itself. It is here on a
            # BICYCLE POWER device type on purpose: Table 4-1 keys the common
            # range on transmission type, not device type, so a power meter
            # carrying weather data is the specified case, not an oddity.
            (TestCommonPage84.GOLDEN, ap.PAGE_COMMON_SUBFIELD),
        ]
        for raw, page in cases:
            with self.subTest(page=page):
                self.assertEqual(ap.decode(raw, ap.BPWR_DEVICE_TYPE)["page"],
                                 page)

    def test_type_keyed_profiles_reach_their_decoders(self):
        # Tracker, RD and Controls decoders existed before decode() reached
        # them; the radar joined the same table.
        self.assertIn("targets", ap.decode(bytes([0x30]) + bytes(7),
                                           ap.RDR_DEVICE_TYPE))
        self.assertIn("command", ap.decode(ap.encode_rdr_command(0),
                                           ap.RDR_DEVICE_TYPE))
        trk = ap.decode(ap.encode_trk_location_1(3, 1500, 128, 0, 0),
                        ap.TRK_DEVICE_TYPE)
        self.assertNotIn("raw", trk)
        ctl = ap.decode(ap.encode_ctrl_generic(1, 2, 3, 0), ap.CTRL_DEVICE_TYPE)
        self.assertNotIn("raw", ctl)
        self.assertEqual(ap.PROFILES["radar"]["period"], 4084)
        self.assertEqual(ap.PROFILES["radar"]["device_type"], 0x28)

    def test_unknown_page_is_returned_raw_rather_than_guessed_at(self):
        raw = bytes([0x77]) + bytes(7)
        got = ap.decode(raw, ap.BPWR_DEVICE_TYPE)
        self.assertEqual(got["page"], 0x77)
        self.assertEqual(got["raw"], raw)

    def test_short_payload_is_an_error(self):
        with self.assertRaises(ValueError):
            ap.decode(bytes(7), ap.BPWR_DEVICE_TYPE)

    def test_profiles_agree_with_the_page_constants(self):
        # ant_sim.py and ant_verify.py both read PROFILES. If a period drifts
        # between them the symptom is a loss percentage, not an exception, so
        # the table is pinned here instead.
        self.assertEqual(ap.PROFILES["power"]["period"], 8182)
        self.assertEqual(ap.PROFILES["power"]["device_type"], 0x0B)
        self.assertEqual(ap.PROFILES["csc"]["period"], 8086)
        self.assertEqual(ap.PROFILES["csc"]["device_type"], 0x79)
        self.assertEqual(ap.PROFILES["power-torque"]["pages"], (0x11, 0x12))
        self.assertEqual(ap.PROFILES["heart-rate"]["period"], 8070)
        self.assertEqual(ap.PROFILES["heart-rate"]["device_type"], 0x78)
        self.assertEqual(ap.PROFILES["fec-bike"]["device_type"], 0x11)
        self.assertEqual(ap.PROFILES["fec-bike"]["period"], 8192)
        self.assertEqual(ap.PROFILES["fec-bike"]["pages"], (0x10, 0x19))


class TestShiftingPages(unittest.TestCase):
    """Mirrors radiant/tests/src/test_profile_shift.c byte for byte."""

    def test_status_bit_placement(self):
        raw = ap.encode_shf_status(7, 10, 2, 12, 3, trim_seq=3,
                                   invalid_in_rear=1, invalid_out_rear=2,
                                   invalid_in_front=3, invalid_out_front=4,
                                   fail_rear=5, fail_front=6)
        self.assertEqual(raw, bytes([0x01, 0x07, 0xF3, 0x4A, 0x6C, 0x21,
                                     0x43, 0x65]))
        got = ap.decode(raw, ap.SHF_DEVICE_TYPE)
        self.assertEqual(got["gear_rear"], 10)
        self.assertEqual(got["total_front"], 3)
        self.assertEqual(got["fail_front"], 6)
        self.assertEqual(ap.encode_shf_status(**{k: v for k, v in got.items()
                                                 if k != "page"}), raw)

    def test_gear_rule(self):
        with self.assertRaises(ValueError):
            ap.encode_shf_status(0, 12, 7, 12, 0)
        ap.encode_shf_status(0, 31, 7, 12, 0)
        ap.encode_shf_status(0, 20, 7, 0, 0)
        with self.assertRaises(ValueError):
            ap.encode_shf_status(0, 0, 7, 0, 0, invalid_in_rear=16)

    def test_reserved_nibble_not_interpreted(self):
        got = ap.decode_shf_status(bytes([1, 0, 0x0F, 0, 0, 0, 0, 0]))
        self.assertEqual(got["trim_seq"], 0x0F)

    def test_events(self):
        raw = ap.encode_shf_events(9, [(3, 15), (1, 2), (2, 8)])
        self.assertEqual(raw, bytes([0x02, 0x09, 0x3F, 0x12, 0x28, 0, 0, 0]))
        got = ap.decode(raw, ap.SHF_DEVICE_TYPE)
        self.assertEqual(got["events"][0], {"type": 3, "id": 15, "valid": True})
        for bad in ((0, 9), (3, 1)):
            with self.assertRaises(ValueError):
                ap.encode_shf_events(0, [bad])
        self.assertFalse(ap.shf_event_valid(0, 15))
        self.assertTrue(ap.shf_event_valid(3, 0))
        got = ap.decode_shf_events(bytes([2, 0, 0xFF, 0, 0, 0, 0, 0]))
        self.assertEqual((got["events"][0]["type"], got["events"][0]["id"]),
                         (3, 15))

    def test_functions(self):
        flags = [ap.SHF_FS_SINGLE, ap.SHF_FS_MASK, ap.SHF_FS_DOUBLE,
                 ap.SHF_FS_LONG, 0, 0, 0, ap.SHF_FS_MASK]
        raw = ap.encode_shf_functions(flags)
        self.assertEqual(raw, bytes([0x03, 0xE2, 0x84, 0x00, 0xE0, 0, 0, 0]))
        noisy = bytearray(raw)
        noisy[1] |= 0x11
        self.assertEqual(ap.decode_shf_functions(bytes(noisy))["flags"], flags)
        with self.assertRaises(ValueError):
            ap.encode_shf_functions([1])

    def test_encoders_take_any_iterable_and_always_make_eight_bytes(self):
        # A one-shot iterator was read twice (the padding count saw it empty)
        # and made a nine-byte page (review 2026-12-11).
        raw = ap.encode_shf_events(9, iter([(3, 15)]))
        self.assertEqual(raw, bytes([0x02, 0x09, 0x3F, 0, 0, 0, 0, 0]))
        self.assertEqual(ap.encode_shf_events(9, (e for e in [(3, 15)])), raw)
        self.assertEqual(ap.encode_shf_events(0, [(1, 1)] * 5)[2:7],
                         bytes([0x11] * 5))
        self.assertEqual(len(ap.encode_shf_events(0, [])), 8)
        raw = ap.encode_shf_functions(iter([ap.SHF_FS_SINGLE, ap.SHF_FS_MASK]))
        self.assertEqual(raw, bytes([0x03, 0xE2, 0, 0, 0, 0, 0, 0]))
        self.assertEqual(len(ap.encode_shf_functions([])), 8)
        lead = ap.ShiftingLeader(_shf_components())
        lead.set_functions(f for f in [ap.SHF_FS_SINGLE])
        self.assertEqual(lead.flags[:2], [ap.SHF_FS_SINGLE, 0])

    def test_encoders_refuse_what_does_not_fit(self):
        # Page 3 holds eight function sets and page 2 five events; a ninth
        # flag or a sixth event was dropped without a word.
        with self.assertRaises(ValueError):
            ap.encode_shf_functions([ap.SHF_FS_SINGLE] * 9)
        with self.assertRaises(ValueError):
            ap.encode_shf_functions(iter([0] * 9))
        with self.assertRaises(ValueError):
            ap.encode_shf_events(0, [(1, 1)] * 6)
        with self.assertRaises(ValueError):
            ap.encode_shf_events(0, iter([(1, 1)] * 6))

    def test_trim(self):
        raw = ap.encode_shf_trim(5, 30, 10, 15, 10)
        self.assertEqual(raw, bytes([0x04, 0x05, 0x1E, 0x0A, 0x0F, 0x0A, 0, 0]))
        self.assertEqual(ap.decode_shf_trim(raw)["trim_rear"], 15)
        with self.assertRaises(ValueError):
            ap.encode_shf_trim(5, 30, 10, 15, 11)

    def test_api(self):
        raw = ap.encode_shf_api(0, 1)
        self.assertEqual(raw, bytes([5, 0, 1, 0, 0, 0, 0xFF, 0xFF]))
        self.assertEqual(ap.decode_shf_api(raw)["level"], 1)
        with self.assertRaises(ValueError):
            ap.encode_shf_api(2, 1)

    def test_common_78_79(self):
        raw = ap.encode_common_78(3, 2, 2, 255, 200)
        self.assertEqual(raw, bytes([0x4E, 0xFF, 0x23, 0x02, 0xFF, 0x00,
                                     0xC8, 0x00]))
        self.assertEqual(ap.decode(raw, ap.SHF_DEVICE_TYPE)["component"], 2)
        raw = ap.encode_common_79(3, 2, 20, 0x22222222)
        self.assertEqual(raw, bytes([0x4F, 0x23, 0xFF, 0x14, 0x22, 0x22,
                                     0x22, 0x22]))
        self.assertEqual(ap.encode_common_78(0, 9, 2, 255, 200)[2], 0xFF)
        with self.assertRaises(ValueError):
            ap.encode_common_79(16, 0, 1)

    def test_profile_entry(self):
        self.assertEqual(ap.PROFILES["shifting"]["device_type"], 0x22)
        self.assertEqual(ap.PROFILES["shifting"]["period"], 8192)


def _shf_components():
    return [
        {"id": 0, "hw": 1, "mfr": 255, "model": 100, "sw": 10,
         "serial": 0x11111111, "battery": None},
        {"id": 2, "hw": 2, "mfr": 255, "model": 200, "sw": 20,
         "serial": 0x22222222, "battery": (0, 7, 2)},
        {"id": 4, "hw": 3, "mfr": 255, "model": 300, "sw": 30,
         "serial": 0x33333333, "battery": (0, 2, 4)},
    ]


class TestShiftingLeader(unittest.TestCase):
    """The leader's cadence and request rules; same numbers as the C suite."""

    def run_pages(self, leader, n):
        counts = {}
        for _ in range(n):
            p = leader.next()[0]
            counts[p] = counts.get(p, 0) + 1
        return counts

    def test_level0_only_level0_pages(self):
        lead = ap.ShiftingLeader(_shf_components(), api_level=0, events=False,
                                 functions=False, trim=False)
        c = self.run_pages(lead, 1210)
        self.assertFalse(any(c.get(p) for p in (2, 3, 4, 5)))
        self.assertEqual(c[0x4E], 10)
        self.assertEqual(c[0x4F], 10)
        self.assertEqual(lead.next()[2] & 0x0F, 0x0F)
        self.assertFalse(lead.rx(bytes([0x46, 0xFF, 0xFF, 0, 0xFF, 2, 5, 1])))
        with self.assertRaises(ValueError):
            ap.ShiftingLeader(_shf_components(), api_level=0)

    def test_level1_cadence(self):
        c = self.run_pages(ap.ShiftingLeader(_shf_components()), 960)
        self.assertAlmostEqual(c[2], 240, delta=6)
        self.assertAlmostEqual(c[5], 16, delta=1)
        self.assertAlmostEqual(c[0x52], 4, delta=1)
        self.assertNotIn(3, c)
        self.assertNotIn(0x50, c)

    def test_gear_range_and_counts(self):
        lead = ap.ShiftingLeader(_shf_components())
        for g in range(12):
            self.assertTrue(lead.set_status(gear_rear=g, total_rear=12,
                                            total_front=2))
            self.assertEqual(lead.next()[3] & 0x1F, g)
        self.assertTrue(lead.set_status(invalid_out_rear=1))
        raw = lead.next()
        self.assertEqual(raw[1], 13)
        self.assertFalse(lead.set_status(invalid_out_rear=1))
        with self.assertRaises(ValueError):
            lead.set_status(gear_rear=12)

    def test_functions_emit_config_event_then_page3(self):
        lead = ap.ShiftingLeader(_shf_components())
        self.assertTrue(lead.set_functions([ap.SHF_FS_MASK] * 8))
        self.assertFalse(lead.set_functions([ap.SHF_FS_MASK] * 8))
        first = ap.decode_shf_events(lead.next())
        self.assertEqual(first["events"][0]["id"], 15)
        pages = [lead.next()[0] for _ in range(8)]
        self.assertEqual(pages.count(3), 4)

    def test_trim_in_step_without_event_count(self):
        lead = ap.ShiftingLeader(_shf_components())
        count0 = lead.next()[1]
        for i in range(1, 7):
            self.assertTrue(lead.set_trim(4, 2, min(i, 4), max(0, i - 4)))
            self.assertEqual(ap.decode_shf_trim(lead.next())["trim_seq"], i)
        raw = lead.next()
        while raw[0] != 1:
            raw = lead.next()
        self.assertEqual(raw[2] & 0x0F, 6)
        self.assertEqual(raw[1], count0)

    def test_multi_component_and_lowest_battery(self):
        lead = ap.ShiftingLeader(_shf_components())
        seen78, seen79, n82 = set(), set(), 0
        for _ in range(2400):
            raw = lead.next()
            if raw[0] == 0x4E:
                seen78.add(raw[2] >> 4)
            elif raw[0] == 0x4F:
                seen79.add(raw[1] >> 4)
            elif raw[0] == 0x52:
                n82 += 1
                self.assertEqual(raw[2], 0x42)
        self.assertEqual(seen78, {0, 2, 4})
        self.assertEqual(seen79, {0, 2, 4})
        self.assertGreaterEqual(n82, 9)

    def test_request_rules(self):
        lead = ap.ShiftingLeader(_shf_components())
        req = lambda d1, cnt, page, cmd=1: bytes(  # noqa: E731
            [0x46, 0xFF, 0xFF, d1, 0xFF, cnt, page, cmd])
        self.assertTrue(lead.rx(req(2, 3, 0x52)))
        self.assertEqual([lead.next()[2] for _ in range(3)], [0x22] * 3)
        self.assertFalse(lead.rx(req(0xFF, 2, 5)))
        self.assertTrue(lead.rx(req(0, 2, 5)))
        self.assertEqual(lead.next()[0], 5)
        self.assertTrue(lead.rx(req(0xFF, 0x82, 1)))
        self.assertEqual(lead.req[2], 2)
        self.assertFalse(lead.rx(req(0xFF, 0x80, 1)))
        self.assertFalse(lead.rx(req(0xFF, 1, 1, cmd=2)))
        self.assertFalse(lead.rx(req(0xFF, 1, 0x3F)))
        self.assertFalse(lead.rx(req(0, 1, 0x52)))
        self.assertFalse(lead.rx(req(9, 1, 0x4F)))

    def test_follower_api_level(self):
        lead = ap.ShiftingLeader(_shf_components())
        self.assertFalse(lead.rx(bytes([5, 0, 1, 0, 0, 0, 0xFF, 0xFF])))
        self.assertTrue(lead.rx(bytes([5, 1, 1, 0, 0, 0, 0xFF, 0xFF])))
        self.assertEqual(lead.follower_api, 1)


class TestRadarPages(unittest.TestCase):
    """Bike Radar 0x28. Vectors mirror radiant/tests/src/test_profile_radar.c."""

    TWO = bytes.fromhex("3009090a05005300")

    def test_targets_round_trip(self):
        raw = ap.encode_rdr_targets(0x30, [(1, 1, 10, 3), (2, 2, 20, 5)])
        self.assertEqual(raw, self.TWO)
        got = ap.decode(raw, ap.RDR_DEVICE_TYPE)
        self.assertEqual(got["active"], 2)
        t2 = got["targets"][1]
        self.assertEqual((t2["index"], t2["threat"], t2["side"]), (2, 2, 2))
        self.assertEqual((t2["range_m"], t2["speed_mps"]), (62.5, 15.2))
        self.assertFalse(got["targets"][2]["valid"])

    def test_page_49_indices_and_full_scale(self):
        raw = ap.encode_rdr_targets(0x31, [(3, 3, 63, 15)] * 4)
        self.assertEqual(raw, bytes([0x31]) + b"\xff" * 7)
        got = ap.decode(raw, ap.RDR_DEVICE_TYPE)
        self.assertEqual([t["index"] for t in got["targets"]], [5, 6, 7, 8])
        self.assertEqual(got["targets"][3]["range_m"], 196.875)

    def test_threat_none_zeroes_the_target(self):
        self.assertEqual(ap.encode_rdr_targets(0x30, [(0, 2, 40, 9)]),
                         bytes([0x30]) + bytes(7))

    def test_varia_idle_and_background_pages(self):
        # On air from all three Garmin units, 2026-11-25 C1 capture.
        idle = ap.decode(bytes([0x30]) + bytes(7), ap.RDR_DEVICE_TYPE)
        self.assertEqual(idle["active"], 0)
        b = ap.decode(bytes.fromhex("52ff01ffffff5394"), ap.RDR_DEVICE_TYPE)
        self.assertEqual(b["page"], ap.PAGE_COMMON_BATTERY)

    def test_status_both_reserved_forms(self):
        spec = ap.encode_rdr_status(1, clear_targets=True)
        self.assertEqual(spec, bytes.fromhex("01fdfffffffffffe"))
        legacy = ap.decode(bytes.fromhex("0102ffffffffffff"), ap.RDR_DEVICE_TYPE)
        self.assertEqual((legacy["state"], legacy["clear_targets"],
                          legacy["legacy_reserved"]), (2, False, True))

    def test_command_request_error(self):
        cmd = ap.encode_rdr_command(ap.RDR_CMD_SHUTDOWN)
        self.assertEqual(cmd, bytes.fromhex("02fdffffffffffff"))
        self.assertEqual(ap.decode(cmd, 0x28)["command"], 1)
        with self.assertRaises(ValueError):
            ap.encode_rdr_command(2)
        req = ap.decode(ap.encode_common_70(0x52, 2), 0x28)
        self.assertEqual((req["requested_page"], req["count"], req["acked"]),
                         (0x52, 2, False))
        err = ap.encode_common_87(0x0F, 1, 1, 0x12345678)
        self.assertEqual(err, bytes.fromhex("57ff4f0178563412"))
        self.assertEqual(ap.decode(err, 0x28)["profile_code"], 1)


class TestVariaGolden(unittest.TestCase):
    """On-air frames from three Garmin units (tools/vectors/varia-*.antcap).

    The source rule for this profile: where the units were heard, they are
    the authority - every frame decodes, and the codecs reproduce the radar's
    target and status pages byte for byte."""

    import os as _os
    RADAR = _os.path.join(_os.path.dirname(__file__), "vectors",
                          "varia-radar-onair.antcap")

    def setUp(self):
        self.recs = ap.read_capture_records(self.RADAR)

    def test_every_radar_frame_decodes(self):
        self.assertGreater(len(self.recs), 50)
        for r in self.recs:
            with self.subTest(frame=r.payload.hex()):
                self.assertNotIn("raw", ap.decode(r.payload, r.device_type))

    def test_target_pages_reencode_byte_for_byte(self):
        n = 0
        for r in self.recs:
            if r.payload[0] not in (0x30, 0x31):
                continue
            d = ap.decode(r.payload, r.device_type)
            tg = [(t["threat"], t["side"], t["range_code"], t["speed_code"])
                  for t in d["targets"]]
            self.assertEqual(ap.encode_rdr_targets(r.payload[0], tg),
                             r.payload, r.payload.hex())
            # Seen on air: a threat-0 slot never carries data, and live
            # targets are packed from slot 1 (no gaps).
            live = [t["valid"] for t in d["targets"]]
            self.assertEqual(live, sorted(live, reverse=True))
            n += 1
        self.assertGreater(n, 10)

    def test_status_pages_both_reserved_forms_reencode(self):
        forms = set()
        for r in self.recs:
            if r.payload[0] != ap.PAGE_RDR_STATUS:
                continue
            d = ap.decode(r.payload, r.device_type)
            forms.add(d["legacy_reserved"])
            self.assertEqual(ap.encode_rdr_status(d["state"], d["clear_targets"],
                                                  d["legacy_reserved"]),
                             r.payload)
        # RTL510 sends the legacy 0x00 form, RTL515/820 the spec's 0x3F.
        self.assertEqual(forms, {True, False})

    def test_whole_c2_c3_corpus_has_zero_decode_errors(self):
        import glob
        here = self._os.path.dirname(__file__)
        files = sorted(glob.glob(self._os.path.join(
            here, "..", "archive", "captures", "radio",
            "2026-11-25-varia-c[23]-*.antcap")))
        if not files:
            self.skipTest("session captures not present")
        n = 0
        for path in files:
            for r in ap.read_capture_records(path):
                if r.device_type != ap.RDR_DEVICE_TYPE or r.kind != "B":
                    continue
                self.assertNotIn("raw", ap.decode(r.payload, r.device_type),
                                 f"{path}: {r.payload.hex()}")
                n += 1
        self.assertGreater(n, 20000)

    def test_battery_page_carries_one_battery(self):
        b = [r.payload for r in self.recs if r.payload[0] == 0x52]
        self.assertTrue(b)
        self.assertTrue(all(p[2] == 0x01 for p in b))

    LIGHT = _os.path.join(_os.path.dirname(__file__), "vectors",
                          "varia-light-onair.antcap")

    def test_every_light_frame_decodes_and_reencodes(self):
        recs = ap.read_capture_records(self.LIGHT)
        self.assertEqual(len(recs), 97)
        n = 0
        for r in recs:
            with self.subTest(frame=r.payload.hex()):
                d = ap.decode(r.payload, r.device_type)
                self.assertNotIn("raw", d)
                if d["page"] in (0x50, 0x51):
                    continue        # common pages: their own golden tests
                self.assertEqual(ap.encode_lgt_page(d), r.payload)
                n += 1
        self.assertGreater(n, 80)

    def test_light_reserved_forms_seen_on_air(self):
        recs = ap.read_capture_records(self.LIGHT)
        st = [ap.decode(r.payload, r.device_type) for r in recs
              if r.payload[0] == ap.PAGE_LGT_STATE]
        # Byte 3 bit 3 (reserved, spec 0) is 1 on every unit.
        self.assertEqual({d["byte3_reserved"] for d in st}, {1})
        self.assertEqual({d["byte2_bit0"] | d["byte6_bit0"] for d in st}, {0})
        caps = [ap.decode(r.payload, r.device_type) for r in recs
                if r.payload[0] == ap.PAGE_LGT_CAPS]
        # 0x57 / 0x47: the count needs bits 0-5 (Table 7-8's "4 bits" is short).
        self.assertEqual({d["n_secondaries"] for d in caps}, {23, 7})
        # RearVue 820's undocumented page 9 and the 0xF3 manufacturer page.
        pages = {r.payload[0] for r in recs}
        self.assertTrue({0x09, 0xF3} <= pages)

    EDGE = ["2101010458 8a6476", "2102ff0458 8a6476",
            "2201288004 1012ff", "2202288104 1012ff", "2201f88204 1001ff",
            "2202f88304 1001ff", "2200f88404 1001ff",
            "46ffffffff 805001", "46ffffffff 820201"]

    def test_edge_commands_reencode(self):
        for h in self.EDGE:
            p = bytes.fromhex(h.replace(" ", ""))
            with self.subTest(frame=h):
                self.assertEqual(ap.encode_lgt_page(ap.decode(p, ap.LGT_DEVICE_TYPE)), p)
        d = ap.decode(bytes.fromhex("21010104588a6476"), ap.LGT_DEVICE_TYPE)
        self.assertEqual((d["main_device"], d["main_trans"] & 0x0F, d["state"]),
                         (25738, ap.LGT_SHARED_TT_LSN, 3))

    def test_whole_light_session_corpus(self):
        import glob
        here = self._os.path.dirname(__file__)
        files = sorted(glob.glob(self._os.path.join(
            here, "..", "archive", "captures", "radio",
            "2026-11-25-varia-c[237]-*.antcap")))
        if not files:
            self.skipTest("session captures not present")
        n = 0
        for path in files:
            for r in ap.read_capture_records(path):
                if r.device_type not in (ap.LGT_DEVICE_TYPE, ap.LGT_SHARED_DEVICE_TYPE):
                    continue
                d = ap.decode(r.payload, r.device_type)
                self.assertNotIn("raw", d, f"{path}: {r.payload.hex()}")
                if d["page"] not in (0x50, 0x51):
                    bc = (ap.lgt_from_shared(r.payload)
                          if r.device_type == ap.LGT_SHARED_DEVICE_TYPE else r.payload)
                    self.assertEqual(ap.encode_lgt_page(d), bytes(bc), path)
                n += 1
        self.assertGreater(n, 100)


class TestLightPages(unittest.TestCase):
    """Bike Lights codecs; same vectors as radiant/tests/src/test_profile_light.c."""

    def test_fresh_state_encodes_spec_reserved(self):
        p = ap.encode_lgt_state(1, 0, 2, 1, n_sublights=2,
                                intensity=ap.LGT_INTENSITY_AUTO)
        self.assertEqual(p.hex(), "01014002ffff04fe")

    def test_state_rejects_reserved(self):
        for m in range(15, 48):
            with self.assertRaises(ValueError):
                ap.encode_lgt_state(1, 0, 1, m)
        ap.encode_lgt_state(1, 0, 1, 63)
        with self.assertRaises(ValueError):
            ap.encode_lgt_state(1, 0, 1, 1, intensity=101)
        ap.encode_lgt_state(1, 0, 1, 1, intensity=ap.LGT_INTENSITY_BRAKE)
        with self.assertRaises(ValueError):
            ap.encode_lgt_state(64, 0, 1, 1)

    def test_caps_mask_spans_both_bytes(self):
        modes = sum(1 << m for m in range(1, 15))
        p = ap.encode_lgt_caps(1, n_modes=14, n_secondaries=63, sync_brake=True,
                               intensity_capable=True, std_modes=modes)
        self.assertEqual(p[4:7].hex(), "bffeff")
        self.assertEqual(ap.decode_lgt_caps(p)["std_modes"], modes)
        with self.assertRaises(ValueError):
            ap.encode_lgt_caps(1, std_modes=1)

    def test_sub_state_pairs(self):
        a = {"index": 3, "light_type": 4, "toggle": True, "high_beam": True,
             "mode": 11, "intensity": 0x7E, "battery_low": True}
        b = {"index": 4, "light_type": 5, "mode": 13, "intensity": 50}
        p = ap.encode_lgt_sub_state(1, [a, b])
        self.assertEqual(p.hex(), "0301a32efe053432")
        d = ap.decode_lgt_sub_state(p)
        self.assertEqual([s["index"] for s in d["sub"]], [3, 4])
        self.assertEqual(ap.encode_lgt_sub_state(1, [a])[5:].hex(), "000000")
        with self.assertRaises(ValueError):
            ap.encode_lgt_sub_state(1, [a, dict(b, index=2)])
        with self.assertRaises(ValueError):
            ap.encode_lgt_sub_state(1, [dict(a, index=4)])

    def test_sub_caps_and_sub_modes(self):
        p = ap.encode_lgt_sub_caps(1, 2, beam=True, n_modes=6, part_of_principal=True,
                                   std_modes=(1 << 1) | (1 << 14), light_types=1)
        self.assertEqual(p.hex(), "04011a0aff024001")
        self.assertEqual(ap.encode_lgt_sub_modes(1, 2, 0x8001).hex(), "0601020000000180")

    def test_spec_mode_pattern_example(self):
        # 7.8.6.1: O O O M O H H => byte 5 0x80, byte 6 0x3C, byte 7 0x00.
        seg = [0, 0, 0, 2, 0, 3, 3]
        p = ap.encode_lgt_mode(1, 48, ap.LGT_PATTERN_DEFINED, seg, segment_10ms=5)
        self.assertEqual(p.hex(), "0501b0050080" + "3c00")
        self.assertEqual(ap.lgt_mode_segments(seg), 7)
        self.assertEqual(ap.decode_lgt_mode(p)["seg"], seg + [0] * 5)

    def test_beacon_rotated_to_end_lit(self):
        seg = [0] * 11 + [3]
        p = ap.encode_lgt_mode(1, 63, ap.LGT_PATTERN_DEFINED, seg, segment_10ms=10,
                               colour=3)
        self.assertEqual((p[4], p[7]), (0x60, 0xC0))
        self.assertEqual(ap.lgt_mode_segments(seg), 12)
        self.assertEqual(ap.lgt_mode_segments([3] + [0] * 11), 1)

    def test_mode_rejects(self):
        with self.assertRaises(ValueError):
            ap.encode_lgt_mode(1, 50, ap.LGT_PATTERN_DEFINED, [3])
        with self.assertRaises(ValueError):
            ap.encode_lgt_mode(1, 50, ap.LGT_PATTERN_DEFINED, [0], segment_10ms=1)
        with self.assertRaises(ValueError):
            ap.encode_lgt_mode(1, 50, 3, [3], segment_10ms=1)
        ap.encode_lgt_mode(1, 50, ap.LGT_PATTERN_STEADY)

    def test_ident_main_id_supplement(self):
        self.assertEqual(ap.encode_lgt_mfr(2, 0x0A, 1, 0x0E08).hex(), "1002000a0100080e")
        self.assertEqual(ap.encode_lgt_product(2, 0xFF, 0x28, 0xCD0FE825).hex(),
                         "1102ff2825e80fcd")
        p = ap.encode_lgt_main_id(25738, 0x75)
        self.assertEqual(p.hex(), "12ffffffff8a6475")
        with self.assertRaises(ValueError):
            ap.lgt_to_shared(p)
        self.assertEqual(ap.encode_lgt_supplement(1, 0, 75).hex(), "130100000000004b")
        with self.assertRaises(ValueError):
            ap.encode_lgt_supplement(1, 0, 101)

    def test_settings_rejects(self):
        ap.encode_lgt_settings(1, 4, 0, light_type=2)
        for t in (1, 6, 8, 14):
            with self.assertRaises(ValueError):
                ap.encode_lgt_settings(1, 4, 0, light_type=t)
        with self.assertRaises(ValueError):
            ap.encode_lgt_settings(1, 4, 0, auto_setting=3)
        with self.assertRaises(ValueError):
            ap.encode_lgt_settings(1, 4, 0, mode=20)

    def test_disconnect_decimation(self):
        self.assertEqual(ap.encode_lgt_disconnect(0, 4).hex(), "2000040000000000")
        self.assertEqual(ap.encode_lgt_decimation(30000, 1).hex(), "23ffffffff307501")
        with self.assertRaises(ValueError):
            ap.encode_lgt_decimation(1, 2)

    def test_reserved_values_rejected_as_in_c(self):
        bad = [
            lambda: ap.encode_lgt_state(1, 1, 1, 1),             # type 1
            lambda: ap.encode_lgt_state(1, 6, 1, 1),             # type 6
            lambda: ap.encode_lgt_state(1, 0, 0, 1),             # battery 0
            lambda: ap.encode_lgt_state(1, 0, 1, 1, beam_focus=101),
            lambda: ap.encode_lgt_state(1, 0, 1, 1, n_sublights=5),
            lambda: ap.encode_lgt_state(1, 0, 1, 1, seq=256),
            lambda: ap.encode_lgt_caps(1, n_secondaries=3),
            lambda: ap.encode_lgt_caps(1, n_secondaries=64),
            lambda: ap.encode_lgt_sub_caps(1, 5),
            lambda: ap.encode_lgt_sub_modes(1, 0, 0),
            lambda: ap.encode_lgt_mode(1, 20, ap.LGT_PATTERN_STEADY),
            lambda: ap.encode_lgt_mode(1, 50, ap.LGT_PATTERN_STEADY, colour=5),
            lambda: ap.encode_lgt_mode(1, 50, ap.LGT_PATTERN_STEADY, [4]),
            lambda: ap.encode_lgt_supplement(1, 5, 50),
            lambda: ap.encode_lgt_connect(0, 4, 1, 0x76),
            lambda: ap.encode_lgt_connect(1, 4, 1, 0x76, n_secondaries=0),
            lambda: ap.encode_lgt_connect(1, 4, 1, 0x76, n_secondaries=63),
            lambda: ap.encode_lgt_connect(1, 4, 1, 0x76, light_type=1),
            lambda: ap.encode_lgt_request(1, 5, 48, 0),
        ]
        for i, f in enumerate(bad):
            with self.subTest(case=i), self.assertRaises(ValueError):
                f()
        a = {"index": 3, "light_type": 0, "mode": 11, "intensity": 0x7F}
        ap.encode_lgt_sub_state(1, [a])
        for k, v in (("intensity", 101), ("mode", 20), ("light_type", 6)):
            with self.assertRaises(ValueError):
                ap.encode_lgt_sub_state(1, [dict(a, **{k: v})])
        # The absent A+1 (index 0) is still checked, as in C.
        with self.assertRaises(ValueError):
            ap.encode_lgt_sub_state(1, [a, dict(a, index=0, light_type=8)])
        ap.encode_lgt_mode(1, 50, ap.LGT_PATTERN_STEADY, colour=7)
        ap.encode_lgt_connect(0xFF, 4, 1, 0x76, n_secondaries=1)

    def test_shared_exchange(self):
        # RearVue 820 -> RTL515 request on 0x24, and the RTL515's reply.
        d = ap.decode(bytes.fromhex("0246ffffff010101"), ap.LGT_SHARED_DEVICE_TYPE)
        self.assertEqual((d["light_index"], d["requested_page"], d["shared"]),
                         (2, 1, True))
        rep = bytes.fromhex("02012a0804ff101a")
        self.assertEqual(ap.lgt_from_shared(rep).hex(), "01022a0804ff101a")
        self.assertEqual(ap.lgt_to_shared(ap.lgt_from_shared(rep)), rep)
        self.assertEqual(ap.decode(rep, ap.LGT_SHARED_DEVICE_TYPE)["mode"], 4)


class TestRadarMaster(unittest.TestCase):
    """ap.RadarMaster mirrors radiant_profile_radar_next(); same cases as
    radiant/tests/src/test_profile_radar.c."""

    COMMON = {0x50: bytes([0x50]) + bytes(7), 0x51: bytes([0x51]) + bytes(7),
              0x52: bytes([0x52]) + bytes(7)}

    def test_background_one_in_65(self):
        m = ap.RadarMaster(self.COMMON)
        pages = [m.next()[0] for _ in range(650)]
        bg = [i for i, p in enumerate(pages) if p != 0x30]
        self.assertEqual(len(bg), 10)
        self.assertEqual({b - a for a, b in zip(bg, bg[1:], strict=False)}, {65})
        self.assertEqual([pages[i] for i in bg[:3]], [0x50, 0x51, 0x52])

    def test_more_than_four_alternate(self):
        m = ap.RadarMaster(self.COMMON)
        m.set_targets([(1, 0, 5 + i, 2) for i in range(6)])
        pages = [m.next()[0] for _ in range(200)]
        self.assertEqual(pages.count(0x30), 100)
        self.assertEqual(pages.count(0x31), 100)

    def test_spec_only_shutdown_then_off_and_abort(self):
        m = ap.RadarMaster(self.COMMON, power_off_on_command=True)
        self.assertTrue(m.rx(ap.encode_rdr_command(ap.RDR_CMD_SHUTDOWN)))
        out = []
        while (p := m.next()) is not None:
            out.append(p)
        self.assertGreaterEqual(len(out), 21)
        status = [p for p in out if p[0] == 1]
        self.assertTrue(len(status) * 8 >= len(out) >= len(status) * 2)
        self.assertTrue(all(p[1] & 3 == 1 for p in status))

        m = ap.RadarMaster(self.COMMON, power_off_on_command=True)
        m.rx(ap.encode_rdr_command(ap.RDR_CMD_SHUTDOWN))
        m.next()
        m.rx(ap.encode_rdr_command(ap.RDR_CMD_ABORT_SHUTDOWN))
        out = [m.next() for _ in range(200)]
        self.assertNotIn(None, out)
        self.assertGreaterEqual(sum(1 for p in out if p[0] == 1
                                    and p[1] & 3 == 2), 10)
        self.assertEqual(m.state, 0)

    def test_varia_shutdown_command_stays_on(self):
        # Seen on air (C5): every Garmin unit answers the Edge's Shutdown
        # bytes ~1.5 s later with 10.0 s of page 1 state 2 alternating with
        # page 48, then carries on. Same case as the C ztest.
        m = ap.RadarMaster(self.COMMON)
        m.rx(bytes.fromhex("02fdffffffffffff"))     # the Edge's exact bytes
        out = [m.next() for _ in range(200)]
        self.assertNotIn(None, out)
        idx = [i for i, p in enumerate(out) if p[0] == 1]
        self.assertEqual(idx[0], 11)
        self.assertGreaterEqual(idx[-1] - idx[0], 79)
        self.assertTrue(all(out[i][1] & 3 == 2 for i in idx))
        self.assertEqual(set(b - a for a, b in zip(idx, idx[1:], strict=False)), {2})
        self.assertEqual(m.state, 0)

    def test_request_served_and_unsupported_refused(self):
        m = ap.RadarMaster(self.COMMON)
        self.assertTrue(m.rx(ap.encode_common_70(0x51, 2)))
        self.assertEqual([m.next()[0], m.next()[0]], [0x51, 0x51])
        self.assertFalse(m.rx(ap.encode_common_70(0x30, 2)))

    def test_request_count_zero_answered_five_times(self):
        # Seen on air (C4): count byte 0x00 -> five copies from every unit.
        m = ap.RadarMaster(self.COMMON)
        self.assertTrue(m.rx(bytes.fromhex("46ffffffff005201")))
        self.assertEqual([m.next()[0] for _ in range(6)], [0x52] * 5 + [0x30])


class TestCaptureFormat(unittest.TestCase):
    """.antcap v1 and v2 lines: v2 appends kind and RSSI, v1 stays as it was."""

    PAYLOAD = bytes.fromhex("30050a1b000000ff")

    def test_v1_line_is_unchanged(self):
        line = ap.format_capture_line(12.3456789, 0x0B, 0x3A17,
                                      bytes.fromhex("1006ff5039300064"))
        self.assertEqual(line, "12.345679 0B 3A17 1006ff5039300064")
        self.assertEqual(ap.parse_capture_line(line),
                         (12.345679, 0x0B, 0x3A17,
                          bytes.fromhex("1006ff5039300064")))
        record = ap.parse_capture_record(line)
        self.assertIsNone(record.kind)
        self.assertIsNone(record.rssi)

    def test_v2_round_trip(self):
        for kind, rssi in (("B", -61), ("a", None), ("S", 0), ("b", -100)):
            with self.subTest(kind=kind, rssi=rssi):
                line = ap.format_capture_line(1.5, 0x28, 0x1234, self.PAYLOAD,
                                              kind, rssi)
                record = ap.parse_capture_record(line)
                self.assertEqual(tuple(record),
                                 (1.5, 0x28, 0x1234, self.PAYLOAD, kind, rssi))
                # The 4-tuple reader still reads a v2 line.
                self.assertEqual(ap.parse_capture_line(line),
                                 (1.5, 0x28, 0x1234, self.PAYLOAD))

    def test_v2_rejects_unknown_kind_and_bad_column_count(self):
        with self.assertRaises(ValueError):
            ap.format_capture_line(0.0, 0x28, 1, self.PAYLOAD, "X", None)
        with self.assertRaises(ValueError):
            ap.parse_capture_record("1.0 28 0001 30050a1b000000ff B")
        with self.assertRaises(ValueError):
            ap.parse_capture_record("1.0 28 0001 30050a1b000000ff Q -3")
        with self.assertRaises(ValueError):
            ap.format_capture_line(0.0, 0x28, 1, self.PAYLOAD, None, -40)

    def test_files_round_trip_and_pick_their_header(self):
        import os
        import tempfile
        fd, path = tempfile.mkstemp(suffix=".antcap")
        os.close(fd)
        try:
            v1 = [(0.25, 0x78, 7, bytes(8)), (0.5, 0x78, 7, bytes(range(8)))]
            ap.write_capture(path, v1, comments=["v1 test"])
            with open(path) as handle:
                self.assertTrue(handle.readline().startswith("# ant capture v1"))
            self.assertEqual(ap.read_capture(path), v1)

            v2 = [(0.25, 0x28, 7, self.PAYLOAD, "B", -55),
                  (0.5, 0x28, 7, bytes.fromhex("02ff00ffffffffff"), "a", None)]
            ap.write_capture(path, v2)
            with open(path) as handle:
                self.assertTrue(handle.readline().startswith("# ant capture v2"))
            self.assertEqual([tuple(r) for r in ap.read_capture_records(path)],
                             v2)
            self.assertEqual(ap.read_capture(path), [r[:4] for r in v2])
        finally:
            os.unlink(path)


# ---------------------------------------------------------------------------
# The compat layer: RadiANT pages added to an ANT+ device type
# ---------------------------------------------------------------------------


class TestCompatAllocation(unittest.TestCase):
    def test_two_page_numbers_and_the_nibble_that_makes_them_three_bytes(self):
        # Neither tier's layout has a spare bit anywhere (Tier I: [1..2]
        # counter, [3..7] tag; Tier II: [1] window index, [2..7] tag), so the
        # subtype can only live in byte [0], the page number.
        self.assertEqual(ap.COMPAT_PAGE_BEACON, 0x70)
        self.assertEqual(ap.COMPAT_PAGE_ATTEST_TIER_I, 0x71)
        self.assertEqual(ap.COMPAT_PAGE_ATTEST_TIER_II, 0x72)
        self.assertEqual(
            ap.compat_attest_page(ap.COMPAT_SUBTYPE_TIER_I),
            ap.COMPAT_PAGE_ATTEST_TIER_I)
        self.assertEqual(
            ap.compat_attest_page(ap.COMPAT_SUBTYPE_TIER_II),
            ap.COMPAT_PAGE_ATTEST_TIER_II)

    def test_every_compat_page_is_seven_bit(self):
        # Not a style rule. Heart rate cannot express 0x80 or above at all, and
        # the numbers must be the same in every compat profile so a receiver has
        # one rule.
        for page in (ap.COMPAT_PAGE_BEACON, ap.COMPAT_PAGE_ATTEST_TIER_I,
                     ap.COMPAT_PAGE_ATTEST_TIER_II):
            self.assertLessEqual(page, ap.COMPAT_PAGE_MAX)

    def test_the_announcement_never_takes_a_page_number(self):
        # Subtype 0x03 would be page 0x73 under the same rule; it rides frames 2
        # and 3 of the beacon page's set instead. A third page number was
        # rejected on the 7-bit namespace alone.
        self.assertNotIn(ap.compat_attest_page(ap.COMPAT_SUBTYPE_ANNOUNCE),
                         ap._COMPAT_DECODERS)

    def test_speed_and_cadence_is_not_a_compat_device_type(self):
        self.assertNotIn(ap.BSC_COMBINED_DEVICE_TYPE, ap.COMPAT_DEVICE_TYPES)
        self.assertEqual(set(ap.COMPAT_DEVICE_TYPES),
                         {ap.BPWR_DEVICE_TYPE, ap.HRM_DEVICE_TYPE})

    def test_the_constants_mirror_the_crypto_module(self):
        for name in ("COMPAT_DOM", "COMPAT_SUBTYPE_TIER_I",
                     "COMPAT_SUBTYPE_TIER_II", "COMPAT_SUBTYPE_ANNOUNCE",
                     "COMPAT_TIER_I_TAG_BITS", "COMPAT_TIER_II_TAG_BITS",
                     "COMPAT_WINDOW_SIZES", "COMPAT_COUNTDOWN_LENGTHS"):
            with self.subTest(constant=name):
                self.assertEqual(getattr(ap, name), getattr(rc, name))


class TestCompatBeacon(unittest.TestCase):
    def beacon(self, **kwargs) -> ap.CompatBeacon:
        kwargs.setdefault("key_group_hint", bytes([0xAA, 0xBB, 0xCC]))
        return ap.CompatBeacon(**kwargs)

    def test_round_trip_of_a_default_never_node(self):
        b = self.beacon()
        frames = ap.encode_compat_beacon(b)
        self.assertEqual([len(f) for f in frames], [8, 8])
        self.assertEqual(ap.decode_compat_beacon(frames), b)

    def test_round_trip_of_a_node_that_will_go_private(self):
        b = self.beacon(policy=ap.COMPAT_POLICY_COMMAND,
                        private_available=True, pairing_available=True,
                        pairing_open=True, pending_switch=True, window=32,
                        target_device_type=ap.RADIANT_TLM_DEVICE_TYPE,
                        target_device_number=0x9C41, target_period=8182)
        self.assertEqual(ap.decode_compat_beacon(ap.encode_compat_beacon(b)), b)

    def test_the_frame_head_states_the_whole_set(self):
        b = self.beacon()
        steady = ap.encode_compat_beacon(b)
        self.assertEqual([f[1] for f in steady], [0x01, 0x11])
        # ADR 0008 writes frames 2/3 as 0x23/0x33 under (index << 4) |
        # (count - 1); frames 0/1 must restate the new count while the set
        # is four frames long, becoming 0x03/0x13 for the duration.
        announcing = ap.encode_compat_beacon(
            b, frame_count=ap.COMPAT_BEACON_FRAMES_ANNOUNCING)
        self.assertEqual([f[1] for f in announcing], [0x03, 0x13])
        for frame in steady + announcing:
            self.assertEqual(ap.compat_frame_index(frame)[0] < 2, True)

    def test_there_is_no_epoch_anywhere_in_the_beacon(self):
        # The field a joining receiver would most obviously want, refused: for a
        # hostless node the epoch IS the boot counter, so broadcasting it every
        # 30 s fingerprints the device across sessions.
        epoch = 0x0A0B0C0D
        b = self.beacon(key_group_hint=rc.compat_key_group_hint(
            bytes(range(16)), epoch))
        blob = b"".join(ap.encode_compat_beacon(b))
        for order in ("little", "big"):
            self.assertNotIn(epoch.to_bytes(4, order), blob)

    def test_private_available_and_the_policy_must_agree(self):
        with self.assertRaises(ValueError):
            ap.encode_compat_beacon(self.beacon(private_available=True))
        with self.assertRaises(ValueError):
            ap.encode_compat_beacon(
                self.beacon(policy=ap.COMPAT_POLICY_ALWAYS,
                            private_available=False))

    def test_a_never_node_carries_no_locator(self):
        with self.assertRaises(ValueError):
            ap.encode_compat_beacon(self.beacon(target_device_number=0x1234))

    def test_reserved_bits_are_zero_and_a_receiver_says_so(self):
        frames = ap.encode_compat_beacon(self.beacon())
        self.assertEqual(frames[0][7], 0)
        self.assertEqual(frames[1][7], 0)
        for index, byte, bit in ((0, 3, 0x40), (0, 7, 0x01), (1, 7, 0x01)):
            with self.subTest(frame=index, byte=byte):
                broken = [bytearray(f) for f in frames]
                broken[index][byte] |= bit
                with self.assertRaises(ValueError):
                    ap.decode_compat_beacon([bytes(f) for f in broken])

    def test_one_frame_decodes_without_waiting_for_the_other(self):
        # A frame set arrives one frame per 121 messages, so a receiver that
        # could only report a complete pair would say nothing for a minute.
        frames = ap.encode_compat_beacon(
            self.beacon(policy=ap.COMPAT_POLICY_PHYSICAL,
                        private_available=True,
                        target_device_type=0x60, target_device_number=7,
                        target_period=8182))
        first = ap.decode(frames[0], ap.HRM_DEVICE_TYPE)
        self.assertEqual(first["kind"], "beacon")
        self.assertEqual(first["frame_index"], 0)
        self.assertEqual(first["policy"], ap.COMPAT_POLICY_PHYSICAL)
        self.assertEqual(first["key_group_hint"], bytes([0xAA, 0xBB, 0xCC]))
        second = ap.decode(frames[1], ap.BPWR_DEVICE_TYPE)
        self.assertEqual(second["target_device_type"], 0x60)
        self.assertEqual(second["target_period"], 8182)

    def test_the_window_code_is_the_documented_mapping(self):
        for code, window in enumerate((4, 8, 16, 32)):
            self.assertEqual(ap.compat_window_for_code(code), window)
            self.assertEqual(ap.compat_window_code(window), code)
        with self.assertRaises(ValueError):
            ap.compat_window_code(6)

    def test_v1_refuses_to_announce_opportunistic_attestation(self):
        # The field is specified so that turning it on later is a configuration
        # change rather than a format break. Emitting it now would be a claim
        # this build cannot honour.
        with self.assertRaises(ValueError):
            ap.encode_compat_beacon(
                self.beacon(mode=ap.COMPAT_MODE_OPPORTUNISTIC))


class TestCompatAnnounce(unittest.TestCase):
    KEY = bytes(range(16))

    def frame_a(self, **kwargs) -> bytes:
        kwargs.setdefault("target_device_type", ap.RADIANT_TLM_DEVICE_TYPE)
        kwargs.setdefault("target_device_number", 0x9C41)
        kwargs.setdefault("target_period", 8182)
        return ap.encode_compat_announce_a(ap.CompatAnnounce(**kwargs))

    def test_round_trip(self):
        raw = self.frame_a(reason=ap.COMPAT_REASON_PHYSICAL, countdown=8)
        self.assertEqual(raw[0], ap.COMPAT_PAGE_BEACON)
        self.assertEqual(raw[1], 0x23)
        got = ap.decode(raw, ap.HRM_DEVICE_TYPE)
        self.assertEqual(got["kind"], "announce")
        self.assertEqual(got["announce"].target_device_number, 0x9C41)
        self.assertEqual(got["announce"].reason, ap.COMPAT_REASON_PHYSICAL)
        self.assertEqual(got["announce"].countdown, 8)

    def test_the_countdown_counts_promoted_intervals_not_messages(self):
        # Six bits of messages would top out at 63 and the longest legal
        # countdown is K = 128. Six bits of eight-message intervals reaches 504.
        raw = self.frame_a(countdown=ap.COMPAT_COUNTDOWN_MAX)
        got = ap.decode(raw, ap.BPWR_DEVICE_TYPE)
        self.assertEqual(got["countdown_messages"], 63 * 8)
        longest = max(ap.COMPAT_COUNTDOWN_LENGTHS)
        self.assertGreaterEqual(got["countdown_messages"], longest)
        self.assertEqual(ap.COMPAT_BEACON_PROMOTED_INTERVAL, 8)

    def test_frame_b_tags_frame_a_and_a_replay_fails_on_the_counter(self):
        frame_a = self.frame_a(countdown=4)
        tag = rc.compat_announce_tag(self.KEY, 42, 0x3A17, 7, frame_a)
        frame_b = ap.encode_compat_announce_b(tag)
        self.assertEqual(frame_b[1], 0x33)
        self.assertEqual(ap.decode(frame_b, ap.HRM_DEVICE_TYPE)["tag"], tag)
        # The same frame A under a later attestation counter is a different tag,
        # which is what makes a captured announcement useless afterwards.
        self.assertNotEqual(
            rc.compat_announce_tag(self.KEY, 42, 0x3A17, 8, frame_a), tag)
        # And a flipped countdown byte does not verify against the old tag.
        forged = bytearray(frame_a)
        forged[7] ^= 0x01
        self.assertNotEqual(
            rc.compat_announce_tag(self.KEY, 42, 0x3A17, 7, bytes(forged)), tag)

    def test_the_announcement_subtype_is_neither_tier(self):
        frame_a = self.frame_a()
        announce = rc.compat_announce_tag(self.KEY, 1, 2, 3, frame_a)
        tier2 = rc.compat_tier2_tag(self.KEY, 1, 2, 3, [frame_a] * 3)
        self.assertNotEqual(announce, tier2)
        self.assertNotEqual(announce[:5],
                            rc.compat_tier1_tag(self.KEY, 1, 2, 3))

    def test_a_reserved_reason_and_an_eight_bit_device_type_are_refused(self):
        with self.assertRaises(ValueError):
            self.frame_a(reason=ap.COMPAT_REASON_RESERVED)
        with self.assertRaises(ValueError):
            self.frame_a(target_device_type=0x80)
        with self.assertRaises(ValueError):
            self.frame_a(countdown=64)


class TestCompatAttestation(unittest.TestCase):
    KEY = bytes(range(16))

    def test_tier_one_round_trip(self):
        tag = rc.compat_tier1_tag(self.KEY, 42, 0x3A17, 0x0102)
        raw = ap.encode_compat_attest_tier1(0x0102, tag)
        self.assertEqual(len(raw), 8)
        self.assertEqual(raw[0], ap.COMPAT_PAGE_ATTEST_TIER_I)
        got = ap.decode(raw, ap.HRM_DEVICE_TYPE)
        self.assertEqual(got["kind"], "attestation")
        self.assertEqual(got["subtype"], ap.COMPAT_SUBTYPE_TIER_I)
        self.assertEqual(got["att_counter"], 0x0102)
        self.assertEqual(got["tag"], tag)

    def test_tier_two_round_trip(self):
        window = [bytes([i] * 8) for i in range(7)]
        tag = rc.compat_tier2_tag(self.KEY, 42, 0x3A17, 5, window)
        raw = ap.encode_compat_attest_tier2(5, tag)
        self.assertEqual(raw[0], ap.COMPAT_PAGE_ATTEST_TIER_II)
        got = ap.decode(raw, ap.BPWR_DEVICE_TYPE)
        self.assertEqual(got["subtype"], ap.COMPAT_SUBTYPE_TIER_II)
        self.assertEqual(got["window_index"], 5)
        self.assertEqual(got["tag"], tag)

    def test_the_page_byte_carries_the_same_nibble_as_the_nonce(self):
        # The subtype is inside the MAC'd block at position 9; the page byte is
        # derived from it rather than being a second, independent statement of
        # it. That is what stops a Tier I and a Tier II tag over the same
        # counter from being separated only by a byte an attacker chooses.
        tier1 = ap.encode_compat_attest_tier1(
            9, rc.compat_tier1_tag(self.KEY, 1, 2, 9))
        tier2 = ap.encode_compat_attest_tier2(
            9, rc.compat_tier2_tag(self.KEY, 1, 2, 9, [bytes(8)] * 3))
        self.assertEqual(tier1[0] & 0x0F, ap.COMPAT_SUBTYPE_TIER_I)
        self.assertEqual(tier2[0] & 0x0F, ap.COMPAT_SUBTYPE_TIER_II)
        self.assertEqual(rc.compat_nonce_block(1, 2, 9, tier1[0] & 0x0F)[9],
                         ap.COMPAT_SUBTYPE_TIER_I)
        self.assertNotEqual(rc.compat_tier1_tag(self.KEY, 1, 2, 9),
                            rc.compat_tier2_tag(self.KEY, 1, 2, 9,
                                                [bytes(8)] * 3)[:5])

    def test_a_tag_of_the_wrong_length_is_refused(self):
        with self.assertRaises(ValueError):
            ap.encode_compat_attest_tier1(0, bytes(6))
        with self.assertRaises(ValueError):
            ap.encode_compat_attest_tier2(0, bytes(5))

    def test_the_toggle_bit_rides_a_compat_page_too(self):
        # On heart rate every page carries it, including the ones this project
        # added. A decoder that forgot would see page 0xF1 and report nothing.
        tag = rc.compat_tier1_tag(self.KEY, 1, 2, 3)
        raw = ap.encode_compat_attest_tier1(3, tag, toggle=True)
        self.assertEqual(raw[0], 0xF1)
        got = ap.decode(raw, ap.HRM_DEVICE_TYPE)
        self.assertEqual(got["page"], ap.COMPAT_PAGE_ATTEST_TIER_I)
        self.assertTrue(got["toggle"])
        self.assertEqual(got["tag"], tag)

    def test_a_compat_page_number_is_not_claimed_on_other_device_types(self):
        # 0x70 sits inside device type 0x60's reserved range. Decoding it as a
        # beacon there would be the "device type is a proof rather than a hint"
        # mistake the registry warns about.
        raw = ap.encode_compat_beacon(
            ap.CompatBeacon(key_group_hint=bytes(3)))[0]
        got = ap.decode(raw, ap.RADIANT_TLM_DEVICE_TYPE)
        self.assertEqual(got["page"], ap.COMPAT_PAGE_BEACON)
        self.assertIn("raw", got)
        self.assertNotIn("kind", got)


def sample_descriptor(**kwargs) -> ap.TlmDescriptor:
    """The node the C suite uses too, field for field.

    Four fields over two data pages covering every packing case: byte-aligned
    and not, signed and unsigned, accumulating and instantaneous. Field 4 (12
    bits at bit 32) is the one where a little-endian packer would silently
    produce a plausible wrong number rather than an error.
    """
    fields = [
        ap.TlmField(id=1, type=0x26, page=1, bit_offset=0, width_code=4),
        ap.TlmField(id=2, type=0x10, page=1, bit_offset=8, width_code=7,
                    exponent=-2),
        ap.TlmField(id=3, type=0x30, page=2, bit_offset=0, width_code=10,
                    accumulate=True),
        ap.TlmField(id=4, type=0x1C, page=2, bit_offset=32, width_code=6,
                    signed=True),
    ]
    kwargs.setdefault("schema_id", 0x2B)
    kwargs.setdefault("period", 8182)
    kwargs.setdefault("fields", fields)
    return ap.TlmDescriptor(**kwargs)


# The shared descriptor-authentication vectors: the same literals are in
# radiant/tests/src/test_profiles.c. A 0x61-shaped node (docs/device-profiles.md
# 5.1: four fields on page 1, X_AUTH, W = 4, period 65535) under one root key,
# with the on-air and provisioned device numbers deliberately different so a
# swap of the two shows up.
DESC_AUTH_ROOT = bytes.fromhex("2b7e151628aed2a6abf7158809cf4f3c")
DESC_AUTH_DEVNUM = 0xC61A
DESC_AUTH_BASE_DEVNUM = 0x4D2E
DESC_AUTH_EPOCH = 0x0001E240


def cgm_descriptor(**kwargs) -> ap.TlmDescriptor:
    fields = [
        ap.TlmField(id=1, type=0x28, page=1, bit_offset=0, width_code=6,
                    exponent=-2),
        ap.TlmField(id=2, type=0x27, page=1, bit_offset=12, width_code=6),
        ap.TlmField(id=3, type=0x40, page=1, bit_offset=24, width_code=2),
        ap.TlmField(id=4, type=0x40, page=1, bit_offset=28, width_code=2),
    ]
    kwargs.setdefault("schema_id", 0x01)
    kwargs.setdefault("period", 65535)
    kwargs.setdefault("fields", fields)
    kwargs.setdefault("flags", ap.TLM_FLAG_X_AUTH)
    kwargs.setdefault("w_code", ap.TLM_W_CODE_4
                      if kwargs["flags"] & ap.TLM_FLAG_X_AUTH else 0)
    return ap.TlmDescriptor(**kwargs)


def desc_auth(epoch: int = DESC_AUTH_EPOCH, epoch_is_time: bool = False,
              **kwargs) -> ap.TlmDescAuth:
    kwargs.setdefault("k_root", DESC_AUTH_ROOT)
    kwargs.setdefault("devnum", DESC_AUTH_DEVNUM)
    kwargs.setdefault("base_devnum", DESC_AUTH_BASE_DEVNUM)
    return ap.TlmDescAuth(epoch=epoch, epoch_is_time=epoch_is_time, **kwargs)


class TestTelemetryBitPacker(unittest.TestCase):
    """The MSB-first field area of device type 0x60.

    These vectors are shared, byte for byte, with
    radiant/tests/src/test_profiles.c - written as literals rather than
    round trips so two implementations aren't just checked against each
    other.
    """

    VECTORS = [
        # (bit offset, width, value, six expected bytes)
        (0, 1, 0x1, "800000000000"),
        (47, 1, 0x1, "000000000001"),
        (8, 8, 0xA5, "00a50000000000"[:12]),
        (4, 12, 0xABC, "0abc0000000000"[:12]),
        (32, 12, 0xFFF, "00000000fff0"),
        (7, 6, 0x2B, "015800000000"),
        (0, 48, 0x0123456789AB, "0123456789ab"),
        (0, 32, 0xDEADBEEF, "deadbeef0000"),
        (3, 10, 0x155, "0aa800000000"),
    ]

    def test_vectors(self):
        for off, width, value, expect in self.VECTORS:
            with self.subTest(off=off, width=width):
                area = bytearray(6)
                ap.pack_bits(area, 48, off, width, value)
                self.assertEqual(bytes(area).hex(), expect)
                self.assertEqual(
                    ap.unpack_bits(bytes(area), 48, off, width), value)

    def test_offset_zero_is_the_most_significant_bit(self):
        # The single fact the whole convention rests on. Stated as its own
        # test so that a change to it fails with the right name.
        area = bytearray(6)
        ap.pack_bits(area, 48, 0, 1, 1)
        self.assertEqual(area[0], 0x80)

    def test_a_field_that_does_not_fit_is_an_error(self):
        area = bytearray(6)
        with self.assertRaises(ValueError):
            ap.pack_bits(area, 48, 41, 8, 0)
        # X_AUTH shrinks the field area to 40 bits, so the same field is legal
        # at one offset and illegal one bit later.
        ap.pack_bits(area, 40, 32, 8, 0)
        with self.assertRaises(ValueError):
            ap.pack_bits(area, 40, 33, 8, 0)

    def test_the_width_table_is_the_documented_one(self):
        self.assertEqual(ap.TLM_WIDTHS,
                         (1, 2, 4, 6, 8, 10, 12, 16, 20, 24, 32, 40, 48))
        for code, bits in enumerate(ap.TLM_WIDTHS):
            self.assertEqual(ap.tlm_width_for_code(code), bits)
            self.assertEqual(ap.tlm_code_for_width(bits), code)
        # 13..15 are reserved and are rejected rather than clamped: a receiver
        # that guesses a width decodes every field after it at a wrong offset.
        with self.assertRaises(ValueError):
            ap.tlm_width_for_code(13)

    def test_sign_extension_is_in_the_fields_own_width(self):
        self.assertEqual(ap.tlm_sign_extend(0xFFF, 12), -1)
        self.assertEqual(ap.tlm_sign_extend(0x800, 12), -2048)
        self.assertEqual(ap.tlm_sign_extend(0x7FF, 12), 2047)
        self.assertEqual(ap.tlm_sign_extend(0xFF, 8), -1)
        self.assertEqual(ap.tlm_sign_extend(1, 1), -1)


class TestTelemetryDescriptor(unittest.TestCase):
    # The exact frames the C encoder produces for sample_descriptor(). Pinned
    # as hex rather than recomputed, so a change on either side of the mirror
    # shows up here as a diff rather than as agreement between two things that
    # moved together.
    GOLDEN = [
        "0005142bf61f3900",
        "0015000000000000",
        "0025012610000100",
        "003502101cfe0108",
        "00450330a8000200",
        "0055041c58000220",
    ]

    def test_the_frames_are_byte_for_byte_what_the_c_encoder_emits(self):
        frames = ap.encode_tlm_descriptor(sample_descriptor())
        self.assertEqual([f.hex() for f in frames], self.GOLDEN)

    def test_frame_index_byte_and_page_number(self):
        frames = ap.encode_tlm_descriptor(sample_descriptor())
        for index, frame in enumerate(frames):
            self.assertEqual(frame[0], ap.PAGE_TLM_DESCRIPTOR)
            # (index << 4) | (count - 1). A frame INDEX, not a counter - one
            # of the two documented exceptions to the counter invariant.
            self.assertEqual(frame[1], (index << 4) | (len(frames) - 1))

    def test_round_trip(self):
        d = sample_descriptor()
        back = ap.decode_tlm_descriptor(ap.encode_tlm_descriptor(d))
        self.assertEqual(back.schema_id, d.schema_id)
        self.assertEqual(back.period, d.period)
        self.assertEqual(back.rf_index, d.rf_index)
        self.assertEqual(back.flags, 0)
        self.assertEqual(back.epoch, 0)
        self.assertEqual(back.fields, d.fields)
        self.assertEqual(back.data_pages, [1, 2])

    def test_every_reserved_field_is_zero(self):
        # docs/radiant-telemetry.md section 11: "Every reservation in this
        # document is populated with zeros in v1." Asserted rather than
        # trusted, because a reserved bit that quietly carries something is a
        # format break the day the phase that owns it arrives.
        frames = ap.encode_tlm_descriptor(sample_descriptor())
        self.assertEqual(frames[0][7] & ap.TLM_FLAG_TRANSFORM_MASK, 0)
        self.assertEqual(frames[0][7] & ap.TLM_FLAG_RSVD_3, 0)
        self.assertEqual(frames[1][2], 0)          # heartbeat, off sparse
        self.assertEqual(frames[1][3], 0)          # W, k, and bits 3..0
        self.assertEqual(bytes(frames[1][4:8]), b"\x00\x00\x00\x00")  # epoch
        for frame in frames[2:]:
            self.assertEqual(frame[4] & 0x03, 0)   # encoding bits 1..0

    def test_a_malformed_schema_is_refused(self):
        cases = {
            "class 0x30 without the accumulate bit":
                dict(index=2, attr="accumulate", value=False),
            "two fields overlapping in one page":
                dict(index=1, attr="bit_offset", value=4),
            "a field past the end of the field area":
                dict(index=2, attr="bit_offset", value=20),
            "two fields sharing an id":
                dict(index=1, attr="id", value=1),
        }
        for name, change in cases.items():
            with self.subTest(name):
                d = sample_descriptor()
                setattr(d.fields[change["index"]], change["attr"],
                        change["value"])
                with self.assertRaises(ValueError):
                    ap.encode_tlm_descriptor(d)

    def test_the_node_may_not_disagree_with_itself_about_its_frequency(self):
        d = sample_descriptor(rf_index=80)
        with self.assertRaises(ValueError):
            ap.encode_tlm_descriptor(d)
        d.flags |= ap.TLM_FLAG_OFF_RF57
        self.assertEqual(len(ap.encode_tlm_descriptor(d)), 6)

    def test_a_sparse_node_without_a_heartbeat_is_refused(self):
        # Without a heartbeat a receiver cannot tell a quiet node from a dead
        # one, and "no data" is the one reading a telemetry system must never
        # produce silently.
        d = sample_descriptor(flags=ap.TLM_FLAG_SPARSE, heartbeat_s=0)
        with self.assertRaises(ValueError):
            ap.encode_tlm_descriptor(d)

    def test_info_bit_3_stays_reserved(self):
        # ADR 0006 keeps the withdrawn X_PRIV bit reserved rather than
        # reclaiming it: revisiting rotation stays a format-compatible change,
        # and announcing a privacy posture in the clear is itself a leak.
        d = sample_descriptor(flags=ap.TLM_FLAG_RSVD_3)
        with self.assertRaises(ValueError):
            ap.encode_tlm_descriptor(d)

    def test_a_transform_needs_the_sealed_encoder(self):
        # Without a key there is no descriptor authentication frame, and a
        # transform announced without one gets an attacker wrong readings out
        # of correctly authenticated packets - so the plain encoder still
        # refuses. With one, the sealed encoder emits it. Reserved transform
        # bits 5 and 4 stay refused either way.
        for flag in (ap.TLM_FLAG_X_AUTH, ap.TLM_FLAG_X_CONF):
            with self.subTest(flag=flag):
                d = cgm_descriptor(flags=flag)
                with self.assertRaises(ValueError):
                    ap.encode_tlm_descriptor(d)
                self.assertEqual(len(ap.encode_tlm_descriptor(d, desc_auth())),
                                 7)
        for flag in (ap.TLM_FLAG_RSVD_5, ap.TLM_FLAG_RSVD_4):
            with self.subTest(flag=flag):
                d = cgm_descriptor(flags=ap.TLM_FLAG_X_AUTH | flag)
                with self.assertRaises(ValueError):
                    ap.encode_tlm_descriptor(d)
                with self.assertRaises(ValueError):
                    ap.encode_tlm_descriptor(d, desc_auth())

    def test_a_receiver_fails_closed_on_a_transform_it_cannot_do(self):
        d = sample_descriptor()
        self.assertTrue(d.may_decode_data)
        d.flags = ap.TLM_FLAG_X_CONF
        self.assertFalse(d.may_decode_data)
        with self.assertRaises(ValueError):
            ap.decode_tlm_data(d, bytes([1, 0, 0, 0, 0, 0, 0, 0]))

    # TODO security item 9, the extension rule. The same frame set as the
    # same hex is in radiant/tests/src/test_profiles.c
    # (test_the_extension_rule_shared_vectors); only frame 0 byte [2] differs.
    EXT_V1 = ("0005142bf61f3900 0015000000000000 0025012610000100 "
              "003502101cfe0108 00450330a8000200 0055041c58000220")

    def _ext_frames(self, version_byte):
        frames = [bytes.fromhex(h) for h in self.EXT_V1.split()]
        frames[0] = frames[0][:2] + bytes([version_byte]) + frames[0][3:]
        return frames

    def test_the_extension_rule_shared_vectors(self):
        # The sample node encodes to the version 1 vector, byte for byte.
        self.assertEqual(
            [f.hex() for f in ap.encode_tlm_descriptor(sample_descriptor())],
            self.EXT_V1.split())
        v1 = ap.decode_tlm_descriptor(self._ext_frames(0x14))
        # Version 2 and 7: layout-compatible, decoded by the v1 layout.
        for version_byte, version in ((0x24, 2), (0x74, 7)):
            d = ap.decode_tlm_descriptor(self._ext_frames(version_byte))
            self.assertEqual(d.version, version)
            self.assertEqual(d.fields, v1.fields)
            self.assertEqual(d.schema_id, v1.schema_id)
            self.assertEqual(d.period, v1.period)
        # Version 8 and 15, and 0: not.
        for version_byte in (0x84, 0xF4, 0x04):
            with self.assertRaises(ValueError):
                ap.decode_tlm_descriptor(self._ext_frames(version_byte))
        # A node still WRITES version 1.
        with self.assertRaises(ValueError):
            ap.encode_tlm_descriptor(sample_descriptor(version=2))

    def test_an_unimplemented_version_is_rejected_not_guessed_at(self):
        frames = ap.encode_tlm_descriptor(sample_descriptor())
        broken = list(frames)
        broken[0] = bytes([frames[0][0], frames[0][1], 0x84]) + frames[0][3:]
        with self.assertRaises(ValueError):
            ap.decode_tlm_descriptor(broken)
        # Field count 15 names an extended descriptor - a different frame set,
        # not fifteen fields.
        broken[0] = bytes([frames[0][0], frames[0][1], 0x1F]) + frames[0][3:]
        with self.assertRaises(ValueError):
            ap.decode_tlm_descriptor(broken)


class TestTelemetryDescriptorAssembly(unittest.TestCase):
    def test_the_set_assembles_backwards_and_through_holes(self):
        frames = ap.encode_tlm_descriptor(sample_descriptor())
        rx = ap.TlmDescriptorRx()
        for index in reversed(range(len(frames))):
            done = rx.feed(frames[index])
            self.assertEqual(done, index == 0,
                             "the set completes when the last hole fills")
        self.assertEqual(rx.take().schema_id, 0x2B)

    def test_other_pages_do_not_disturb_an_assembly(self):
        frames = ap.encode_tlm_descriptor(sample_descriptor())
        rx = ap.TlmDescriptorRx()
        rx.feed(frames[0])
        rx.feed(ap.encode_common_80(1, 0xFF, 1))
        rx.feed(bytes([0x01, 0x07, 0, 0, 0, 0, 0, 0]))
        self.assertFalse(rx.complete)

    def test_a_new_schema_id_abandons_the_partial_set(self):
        # What the schema id is for: a receiver notices a change after reading
        # a SINGLE frame instead of the whole set. Anything already assembled
        # describes the previous schema, and decoding this node's pages against
        # it would put every field at the wrong offset.
        old = ap.encode_tlm_descriptor(sample_descriptor())
        changed = sample_descriptor(schema_id=0x2C)
        changed.fields[0].bit_offset = 16
        changed.fields[1].bit_offset = 24
        new = ap.encode_tlm_descriptor(changed)

        rx = ap.TlmDescriptorRx()
        for frame in old[:-1]:
            rx.feed(frame)
        rx.feed(new[0])
        self.assertFalse(rx.complete)
        self.assertEqual(rx.resets, 1)
        for frame in new[1:]:
            rx.feed(frame)
        self.assertEqual(rx.take().fields[0].bit_offset, 16)


class TestTelemetryDescriptorAuth(unittest.TestCase):
    """The descriptor authentication frame (radiant-telemetry.md section 6,
    radiant-security.md 5.3), and TODO item 4's frame-1 epoch rule.

    The done criterion of TODO item 2: the encoder emits the frame, a
    receiver rejects a descriptor whose frame 1 was altered, and this module
    mirrors the C with shared vectors.
    """

    # Pinned, and the same hex is in radiant/tests/src/test_profiles.c.
    # Checked by hand against the layout: frame 0 = 1|4 fields, schema 01,
    # period ffff, RF 0x39, flags 0x40; frame 1 = heartbeat 0, W code 2 << 6,
    # then the epoch (0x0001e240 LE) or zeros; four field frames; then the tag.
    VECTOR_TIME = [            # epoch_is_time: frame 1 carries the epoch
        "00061401ffff3940",
        "0016008040e20100",
        "0026012818fe0100",
        "003602271800010c",
        "0046034008000118",
        "005604400800011c",
        "00668f7e3281702c",
    ]
    VECTOR_HIDDEN = [          # not real time: frame 1 carries zero
        "00061401ffff3940",
        "0016008000000000",
        "0026012818fe0100",
        "003602271800010c",
        "0046034008000118",
        "005604400800011c",
        "00669971a7acdfc7",
    ]

    @staticmethod
    def frames(vector):
        return [bytes.fromhex(f) for f in vector]

    # -- the encoder ------------------------------------------------------

    def test_the_sealed_frames_are_the_shared_vectors(self):
        for vector, is_time in ((self.VECTOR_TIME, True),
                                (self.VECTOR_HIDDEN, False)):
            with self.subTest(epoch_is_time=is_time):
                got = ap.encode_tlm_descriptor(cgm_descriptor(),
                                               desc_auth(epoch_is_time=is_time))
                self.assertEqual([f.hex() for f in got], vector)
        # Hiding the epoch changes frame 1 and the tag, and nothing else.
        for i in (0, 2, 3, 4, 5):
            self.assertEqual(self.VECTOR_TIME[i], self.VECTOR_HIDDEN[i])

    def test_the_tag_is_the_pinned_construction(self):
        # Rebuilt from the primitives, not from desc_auth_tag(): KDF label
        # "auth" under the provisioned number, nonce under the on-air number
        # with the schema id in the counter slot and domain 0x03, then the
        # six-byte bodies of every frame but the last.
        frames = self.frames(self.VECTOR_HIDDEN)
        k_auth = rc.kdf(DESC_AUTH_ROOT, rc.LABEL_AUTH, DESC_AUTH_EPOCH,
                        DESC_AUTH_BASE_DEVNUM)
        msg = rc.nonce_block(DESC_AUTH_EPOCH, DESC_AUTH_DEVNUM, 0x01,
                             rc.DOM_DESC_MAC)
        msg += b"".join(f[2:8] for f in frames[:-1])
        self.assertEqual(rc.cmac(k_auth, msg)[:6], frames[-1][2:8])

    def test_x_auth_with_sparse_is_refused_and_x_conf_with_sparse_is_not(self):
        # Decided with TODO item 7: the spread tag lags one window, so a
        # sparse burst never carries its own tag and never verifies.
        sparse = dict(heartbeat_s=30, k_code=ap.TLM_K_CODE_3)
        d = cgm_descriptor(flags=ap.TLM_FLAG_X_AUTH | ap.TLM_FLAG_SPARSE,
                           **sparse)
        with self.assertRaises(ValueError):
            ap.encode_tlm_descriptor(d, desc_auth())
        d = cgm_descriptor(flags=ap.TLM_FLAG_X_CONF | ap.TLM_FLAG_SPARSE,
                           **sparse)
        self.assertEqual(len(ap.encode_tlm_descriptor(d, desc_auth())), 7)

    def test_fourteen_fields_and_a_transform_is_seventeen_frames(self):
        fields = [ap.TlmField(id=i + 1, type=0x10, page=1 + i // 5,
                              bit_offset=8 * (i % 5), width_code=4)
                  for i in range(14)]
        d = cgm_descriptor(fields=fields)
        self.assertEqual(d.frame_count, 17)
        with self.assertRaises(ValueError):
            ap.encode_tlm_descriptor(d, desc_auth())
        # Thirteen is the budget.
        d = cgm_descriptor(fields=fields[:13])
        self.assertEqual(len(ap.encode_tlm_descriptor(d, desc_auth())), 16)

    def test_the_descriptor_and_the_seal_may_not_disagree_about_the_epoch(self):
        with self.assertRaises(ValueError):
            ap.encode_tlm_descriptor(cgm_descriptor(epoch=7), desc_auth())
        # Zero, or the same epoch, is fine - and frame 1 still follows the
        # item-4 rule, not d.epoch.
        frames = ap.encode_tlm_descriptor(
            cgm_descriptor(epoch=DESC_AUTH_EPOCH), desc_auth())
        self.assertEqual([f.hex() for f in frames], self.VECTOR_HIDDEN)

    def test_with_a_schedule_frame_it_is_index_2_and_auth_is_last(self):
        d = cgm_descriptor(schedule=ap.TlmSchedule())
        frames = ap.encode_tlm_descriptor(d, desc_auth())
        self.assertEqual(len(frames), 8)
        self.assertEqual(frames[2][2:8], bytes(6))   # the silent schedule
        self.assertEqual(frames[3][2], 1)            # field 1 follows it
        self.assertEqual(frames[-1][1], 0x77)        # index 7 of 8
        back, epoch = ap.decode_tlm_descriptor(frames, desc_auth(epoch=0),
                                               DESC_AUTH_EPOCH)
        self.assertTrue(back.authenticated)
        self.assertEqual(epoch, DESC_AUTH_EPOCH)
        self.assertIsNotNone(back.schedule)
        self.assertEqual(len(back.fields), 4)

    # -- the receiver -----------------------------------------------------

    def test_a_keyless_receiver_learns_the_node_but_not_its_data(self):
        back = ap.decode_tlm_descriptor(self.frames(self.VECTOR_HIDDEN))
        self.assertEqual(back.schema_id, 0x01)
        self.assertEqual(back.period, 65535)
        self.assertEqual(len(back.fields), 4)
        self.assertFalse(back.authenticated)
        self.assertFalse(back.may_decode_data)
        with self.assertRaises(ValueError):
            ap.decode_tlm_data(back, bytes([1, 0, 0, 0, 0, 0, 0, 0]))

    def test_a_verified_receiver_may_decode(self):
        back, epoch = ap.decode_tlm_descriptor(
            self.frames(self.VECTOR_HIDDEN), desc_auth(epoch=0),
            from_epoch=DESC_AUTH_EPOCH - 5)
        self.assertEqual(epoch, DESC_AUTH_EPOCH)
        self.assertTrue(back.authenticated)
        self.assertTrue(back.may_decode_data)
        self.assertEqual(back.epoch, 0, "the decoded epoch is what frame 1 "
                         "said; the recovered one is returned")
        self.assertTrue(back.keyed)

    def test_a_keyed_receiver_refuses_a_plain_set(self):
        # Security review 2026-11-22, the C test of the same name: a plain set
        # with the genuine schema id, under the key, used to come back
        # decodable and read a genuine sealed page through its own schema.
        sealed_page = bytes([0x01, 0x00, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC])
        frames = ap.encode_tlm_descriptor(cgm_descriptor(flags=0))
        self.assertEqual(frames[0][3], 0x01)
        back, epoch = ap.decode_tlm_descriptor(
            frames, desc_auth(epoch=0), from_epoch=DESC_AUTH_EPOCH - 5)
        self.assertIsNone(epoch)
        self.assertEqual(back.schema_id, 0x01)
        self.assertFalse(back.authenticated)
        self.assertFalse(back.may_decode_data)
        with self.assertRaises(ValueError):
            ap.decode_tlm_data(back, sealed_page)
        self.assertTrue(back.keyed)
        # Through the assembler, the same.
        rx = ap.TlmDescriptorRx()
        for f in frames:
            rx.feed(f)
        back, epoch = rx.take(desc_auth(epoch=0),
                              from_epoch=DESC_AUTH_EPOCH - 5)
        self.assertIsNone(epoch)
        self.assertFalse(back.may_decode_data)
        # The keyless take is the plain node's path, and stays open.
        back = rx.take()
        self.assertFalse(back.keyed)
        self.assertTrue(back.may_decode_data)
        self.assertEqual(len(ap.decode_tlm_data(back, sealed_page)["values"]),
                         4)

    def test_a_plain_set_after_a_sealed_one_is_refused(self):
        rx = ap.TlmDescriptorRx()
        for f in self.frames(self.VECTOR_HIDDEN):
            rx.feed(f)
        back, epoch = rx.take(desc_auth(epoch=0),
                              from_epoch=DESC_AUTH_EPOCH - 5)
        self.assertTrue(back.may_decode_data)
        # Same schema id, transform bits gone: the count changes, the
        # assembler restarts, and the keyed take refuses what it assembles.
        for f in ap.encode_tlm_descriptor(cgm_descriptor(flags=0)):
            rx.feed(f)
        back, epoch = rx.take(desc_auth(epoch=0),
                              from_epoch=DESC_AUTH_EPOCH - 5)
        self.assertIsNone(epoch)
        self.assertEqual(back.flags, 0)
        self.assertFalse(back.may_decode_data)

    def test_a_keyed_receiver_refuses_a_reserved_bit_only_set(self):
        frames = self.frames(self.VECTOR_HIDDEN)
        f0 = bytearray(frames[0])
        f0[7] = (f0[7] & ~ap.TLM_FLAG_X_AUTH) | ap.TLM_FLAG_RSVD_5
        f1 = bytearray(frames[1])
        f1[3] &= 0x3F                     # no X_AUTH, so no MAC window
        frames[0], frames[1] = bytes(f0), bytes(f1)
        ap.decode_tlm_descriptor(frames)  # well formed, keyless
        back, epoch = ap.decode_tlm_descriptor(
            frames, desc_auth(epoch=0), from_epoch=DESC_AUTH_EPOCH - 5)
        self.assertIsNone(epoch)
        self.assertFalse(back.authenticated)
        self.assertFalse(back.may_decode_data)
        self.assertTrue(back.keyed)

    def test_every_altered_body_byte_fails(self):
        # Frame 1 (heartbeat, W, the clock nibble, the epoch) and every field
        # frame (id, type, encoding, exponent, page, offset): one flipped bit
        # anywhere in the covered bodies and the tag no longer verifies.
        for vector in (self.VECTOR_TIME, self.VECTOR_HIDDEN):
            frames = self.frames(vector)
            for i in range(len(frames) - 1):
                for b in range(2, 8):
                    with self.subTest(frame=i, byte=b):
                        bad = list(frames)
                        bad[i] = bad[i][:b] + bytes([bad[i][b] ^ 0x01]) \
                            + bad[i][b + 1:]
                        self.assertFalse(ap.tlm_desc_auth_verify(
                            bad, desc_auth()))
                        self.assertIsNone(ap.tlm_desc_auth_find_epoch(
                            bad, desc_auth(), DESC_AUTH_EPOCH))

    def test_altered_sets_fail(self):
        frames = self.frames(self.VECTOR_TIME)
        other = ap.encode_tlm_descriptor(
            cgm_descriptor(), desc_auth(epoch=DESC_AUTH_EPOCH + 1,
                                        epoch_is_time=True))
        cases = {
            "a field frame dropped": frames[:3] + frames[4:],
            "a field frame duplicated": frames[:4] + frames[3:],
            "two field frames swapped":
                frames[:2] + [frames[3], frames[2]] + frames[4:],
            "frame 1 spliced from the next epoch's set":
                [frames[0], other[1]] + frames[2:],
            "the next epoch's tag on this epoch's bodies":
                frames[:-1] + [other[-1]],
        }
        for name, bad in cases.items():
            with self.subTest(name):
                for epoch in (DESC_AUTH_EPOCH, DESC_AUTH_EPOCH + 1):
                    self.assertFalse(ap.tlm_desc_auth_verify(
                        bad, desc_auth(), epoch))
        for name, auth in {
            "wrong on-air device number":
                desc_auth(devnum=DESC_AUTH_DEVNUM ^ 1),
            "wrong provisioned device number":
                desc_auth(base_devnum=DESC_AUTH_BASE_DEVNUM ^ 1),
            "device numbers swapped":
                desc_auth(devnum=DESC_AUTH_BASE_DEVNUM,
                          base_devnum=DESC_AUTH_DEVNUM),
            "wrong key": desc_auth(k_root=bytes(16)),
        }.items():
            with self.subTest(name):
                self.assertFalse(ap.tlm_desc_auth_verify(frames, auth))

    def test_the_epoch_search_is_forward_only_and_bounded(self):
        frames = self.frames(self.VECTOR_HIDDEN)
        for k in range(ap.TLM_AUTH_EPOCH_SPAN + 1):
            with self.subTest(k=k):
                self.assertEqual(ap.tlm_desc_auth_find_epoch(
                    frames, desc_auth(epoch=0), DESC_AUTH_EPOCH - k),
                    DESC_AUTH_EPOCH)
        self.assertIsNone(ap.tlm_desc_auth_find_epoch(
            frames, desc_auth(epoch=0),
            DESC_AUTH_EPOCH - ap.TLM_AUTH_EPOCH_SPAN - 1))
        # Never backwards: a receiver that already knows a newer epoch does
        # not find this one.
        self.assertIsNone(ap.tlm_desc_auth_find_epoch(
            frames, desc_auth(epoch=0), DESC_AUTH_EPOCH + 1))

    def test_a_replayed_old_descriptor_is_refused(self):
        # Frame 1 shows its epoch (real time): verified under exactly that one,
        # and refused below what the receiver already knows.
        frames = self.frames(self.VECTOR_TIME)
        self.assertEqual(ap.tlm_desc_auth_find_epoch(
            frames, desc_auth(epoch=0), DESC_AUTH_EPOCH), DESC_AUTH_EPOCH)
        self.assertIsNone(ap.tlm_desc_auth_find_epoch(
            frames, desc_auth(epoch=0), DESC_AUTH_EPOCH + 1))
        _, epoch = ap.decode_tlm_descriptor(frames, desc_auth(epoch=0),
                                            DESC_AUTH_EPOCH + 1)
        self.assertIsNone(epoch)

    # -- the scheduler ----------------------------------------------------

    def test_a_reseal_mid_burst_never_yields_a_mixed_set(self):
        d = cgm_descriptor()
        e1, e2 = DESC_AUTH_EPOCH, DESC_AUTH_EPOCH + 1
        sched = ap.TlmPageScheduler(
            d, {"data_page": lambda page, counter: ap.encode_tlm_data(
                d, page, counter, {})},
            auth=desc_auth(epoch=e1, epoch_is_time=True))

        # The control: the first three frames of e1's set and the rest of
        # e2's - what continuing the burst after a reseal would hand a
        # receiver - verify under neither epoch.
        old = sched.frames
        new = ap.encode_tlm_descriptor(d, desc_auth(epoch=e2,
                                                    epoch_is_time=True))
        mixed = old[:3] + new[3:]
        self.assertFalse(ap.tlm_desc_auth_verify(mixed, desc_auth(), e1))
        self.assertFalse(ap.tlm_desc_auth_verify(mixed, desc_auth(), e2))

        rx = ap.TlmDescriptorRx()
        verified = []
        resealed = False
        for _slot in range(2 * ap.RADIANT_TLM_CYCLE):
            kind, body = sched.next()
            if kind != ap.SLOT_DESCRIPTOR:
                continue
            if not resealed and sched.burst_index == 3:
                sched.reseal(desc_auth(epoch=e2, epoch_is_time=True))
                resealed = True
            if rx.feed(body):
                back, epoch = rx.take(desc_auth(epoch=0), e1)
                self.assertTrue(back.authenticated,
                                "a complete set failed verification")
                verified.append(epoch)
                rx = ap.TlmDescriptorRx()
        self.assertTrue(resealed)
        self.assertEqual(verified, [e2, e2],
                         "the interrupted burst restarted under e2, so no "
                         "set completed with e1's first frames")

    def test_reseal_refuses_a_plain_set_and_a_new_shape(self):
        plain = ap.TlmPageScheduler(sample_descriptor(), {})
        with self.assertRaises(ValueError):
            plain.reseal(desc_auth())
        d = cgm_descriptor()
        sched = ap.TlmPageScheduler(d, {}, auth=desc_auth())
        d.fields.pop()
        with self.assertRaises(ValueError):
            sched.reseal(desc_auth(epoch=DESC_AUTH_EPOCH + 1))


class TestTelemetryDataPages(unittest.TestCase):
    def test_round_trip_including_the_unaligned_signed_field(self):
        d = sample_descriptor()
        body = ap.encode_tlm_data(d, 2, 0x12,
                                  {3: 0xFFFFFFF0, 4: -250})
        self.assertEqual(body.hex(), "0212fffffff0f060")
        got = ap.decode_tlm_data(d, body)
        self.assertEqual(got["page"], 2)
        self.assertEqual(got["counter"], 0x12)
        self.assertEqual(got["values"][3], 0xFFFFFFF0)
        self.assertEqual(got["values"][4], -250)
        # Bits the schema does not claim are zero: page 2 uses 0..43, so the
        # low nibble of byte [7] is untouched and stays zero, because a later
        # schema may claim it and a receiver mid-change would read a stale
        # value as a number.
        self.assertEqual(body[7] & 0x0F, 0)

    def test_byte_1_is_the_event_counter_and_wraps(self):
        d = sample_descriptor()
        self.assertEqual(ap.encode_tlm_data(d, 1, 300, {})[1], 44)

    def test_an_accumulating_field_wraps_rather_than_saturating(self):
        # Section 5: the transmitted value is a running total in the field's
        # declared width and it is MEANT to wrap.
        d = sample_descriptor()
        body = ap.encode_tlm_data(d, 2, 0, {3: (1 << 32) + 255})
        self.assertEqual(ap.decode_tlm_data(d, body)["values"][3], 255)

    def test_the_scale_exponent_produces_the_worked_example(self):
        # docs/radiant-telemetry.md section 7: raw 29315 at exp -2 is 293.15 K.
        d = sample_descriptor()
        self.assertAlmostEqual(ap.tlm_value_si(d.fields[1], 29315), 293.15,
                               places=6)


class TestTelemetryPageScheduler(unittest.TestCase):
    def builders(self, d):
        return {
            "data_page": lambda page, counter: ap.encode_tlm_data(
                d, page, counter, {}),
            "common_80": lambda: ap.encode_common_80(1, 0x00FF, 1),
            # serial = 0xFFFFFFFF, the not-supplied sentinel and the whole of
            # the page 81 privacy rule.
            "common_81": lambda: ap.encode_common_81(1, None),
        }

    def test_the_interleave_is_119_120_over_121(self):
        d = sample_descriptor()
        sched = ap.TlmPageScheduler(d, self.builders(d))
        for _ in range(ap.RADIANT_TLM_CYCLE):    # burn the power-up burst
            sched.next()

        data = 0
        for cycle in range(3):
            for slot in range(ap.RADIANT_TLM_CYCLE):
                kind, body = sched.next()
                if slot <= 5:
                    self.assertEqual(kind, ap.SLOT_DESCRIPTOR,
                                     f"cycle {cycle} slot {slot}")
                    self.assertEqual(body[0], ap.PAGE_TLM_DESCRIPTOR)
                    self.assertEqual(body[1], (slot << 4) | 5)
                elif slot == ap.RADIANT_TLM_SLOT_PAGE_80:
                    self.assertEqual(kind, ap.SLOT_COMMON_80)
                elif slot == ap.RADIANT_TLM_SLOT_PAGE_81:
                    self.assertEqual(kind, ap.SLOT_COMMON_81)
                else:
                    self.assertEqual(kind, ap.SLOT_DATA)
                    data += 1
        # 121 - 6 descriptor - 2 common. The descriptor set is CONSECUTIVE:
        # spreading six frames one per cycle would make a mid-stream join take
        # six cycles instead of one.
        self.assertEqual(data, 3 * 113)

    def test_the_rotation_alternates_and_the_counter_is_the_slot_index(self):
        # TODO item 7: byte [1] advances every SLOT - descriptor and common
        # slots too - because the secured receiver counts time, one per slot.
        d = sample_descriptor()
        sched = ap.TlmPageScheduler(d, self.builders(d))
        expect_page, seen = 1, 0
        for slot in range(3 * ap.RADIANT_TLM_CYCLE):
            kind, body = sched.next()
            if kind != ap.SLOT_DATA:
                continue
            self.assertEqual(body[0], expect_page)
            self.assertEqual(body[1], slot & 0xFF, f"slot {slot}")
            expect_page = 2 if expect_page == 1 else 1
            seen += 1
        self.assertEqual(seen, 3 * 113)
        self.assertGreater(3 * ap.RADIANT_TLM_CYCLE, 256,
                           "the run must cross the counter's wrap")

    def test_the_client_seam_takes_slots_but_never_the_cadence(self):
        d = sample_descriptor()
        offers = []

        def claim(m):
            offers.append(m)
            if m % 3:
                return None
            return bytes([0xF0, m & 0xFF, 0, 0, 0, 0, 0, 0])

        sched = ap.TlmPageScheduler(d, self.builders(d), client=claim)
        claimed = 0
        for slot in range(ap.RADIANT_TLM_CYCLE):
            kind, body = sched.next()
            if slot <= 5:
                self.assertEqual(kind, ap.SLOT_DESCRIPTOR)
            elif slot in (ap.RADIANT_TLM_SLOT_PAGE_80,
                          ap.RADIANT_TLM_SLOT_PAGE_81):
                self.assertIn(kind, (ap.SLOT_COMMON_80, ap.SLOT_COMMON_81))
            elif kind == ap.SLOT_CLIENT:
                self.assertEqual(body[0], 0xF0)
                claimed += 1
            else:
                self.assertEqual(kind, ap.SLOT_DATA)

        # Offered exactly the 113 data slots and no others: a client that could
        # displace a common page or half a descriptor set would be forking the
        # rotation with extra steps.
        self.assertEqual(len(offers), 113)
        self.assertNotIn(0, offers)
        self.assertNotIn(119, offers)
        self.assertNotIn(120, offers)
        self.assertGreater(claimed, 30)

    def test_a_client_with_no_descriptor_still_gets_the_interleave(self):
        # An ANT+ compatibility device type is the actual first caller, and it
        # has no schema of its own. The interleave has to hold with the
        # descriptor slots simply absent, or that plan has to fork this one.
        offers = []

        def claim(m):
            offers.append(m)
            return bytes([0x10, m & 0xFF, 0, 0, 0, 0, 0, 0])

        sched = ap.TlmPageScheduler(None, {
            "common_80": lambda: ap.encode_common_80(1, 0x00FF, 1),
            "common_81": lambda: ap.encode_common_81(1, None),
        }, client=claim)

        kinds = [sched.next()[0] for _ in range(ap.RADIANT_TLM_CYCLE)]
        self.assertEqual(kinds[119], ap.SLOT_COMMON_80)
        self.assertEqual(kinds[120], ap.SLOT_COMMON_81)
        self.assertEqual(len(offers), 119)
        self.assertTrue(all(k == ap.SLOT_CLIENT
                            for i, k in enumerate(kinds) if i < 119))

    def test_a_sparse_node_is_silent_between_heartbeats(self):
        d = sample_descriptor(flags=ap.TLM_FLAG_SPARSE, heartbeat_s=30,
                              k_code=ap.TLM_K_CODE_3)
        sched = ap.TlmPageScheduler(d, {"data_page": self.builders(d)["data_page"]})
        self.assertEqual(sched.hb_slots, 120)

        kinds = [sched.next()[0] for _ in range(3 * 120)]
        self.assertEqual(kinds.count(ap.SLOT_DESCRIPTOR), 3 * 6,
                         "the whole set rides every heartbeat")
        self.assertEqual(kinds.count(ap.SLOT_IDLE), 3 * 120 - 18,
                         "and the node says nothing at all in between")

    def test_a_sparse_event_is_repeated_k_times_with_distinct_counters(self):
        d = sample_descriptor(flags=ap.TLM_FLAG_SPARSE, heartbeat_s=60,
                              k_code=ap.TLM_K_CODE_3)
        sched = ap.TlmPageScheduler(d, {"data_page": self.builders(d)["data_page"]})
        for _ in range(16):          # clear the power-up heartbeat
            sched.next()

        sched.post_event(1)
        counters = [body[1] for kind, body in
                    (sched.next() for _ in range(10))
                    if kind == ap.SLOT_DATA]
        # k = 3, one per slot, spaced by roughly one channel period - there is
        # no retransmission and a scanning receiver may be mid-dwell elsewhere.
        # The counter is the slot index, so the repeats carry consecutive
        # counters (slots 16, 17, 18) and identical bodies: that pair is what
        # tells a receiver they are repeats.
        self.assertEqual(counters, [16, 17, 18])

        # Command 0x06: how a receiver that just joined gets a schema without
        # waiting for the next heartbeat.
        sched.request_descriptor()
        self.assertEqual([sched.next()[0] for _ in range(6)],
                         [ap.SLOT_DESCRIPTOR] * 6)
        self.assertEqual(sched.next()[0], ap.SLOT_IDLE)


class TestTelemetryCommandPages(unittest.TestCase):
    """Layout only. The idempotency rule, the accept window, the tag
    derivation and the backoff on failed verifications all need a key and a
    state machine, and both belong to the phase that turns the command path
    on."""

    def test_command_round_trip(self):
        raw = ap.encode_tlm_command(seq=7, cmd=ap.TLM_CMD_SET_LEVEL,
                                    target=4, arg=0x1234, tag=0xBEEF)
        self.assertEqual(raw[0], ap.PAGE_TLM_COMMAND)
        self.assertEqual(raw[1], 7)          # the counter invariant
        self.assertEqual(raw[6:8], b"\xef\xbe")   # trailing bytes are tag space
        got = ap.decode_tlm_command(raw)
        self.assertEqual(got["cmd"], ap.TLM_CMD_SET_LEVEL)
        self.assertEqual(got["target"], 4)
        self.assertEqual(got["arg"], 0x1234)
        self.assertEqual(got["tag"], 0xBEEF)

    def test_ack_round_trip(self):
        raw = ap.encode_tlm_command_ack(seq=7, result=ap.TLM_RESULT_ALREADY,
                                        cmd=ap.TLM_CMD_SET_BOOL, value=1,
                                        tag=0x0102)
        got = ap.decode_tlm_command_ack(raw)
        self.assertEqual(got["page"], ap.PAGE_TLM_COMMAND_ACK)
        self.assertEqual(got["seq"], 7)
        # "accepted; already executed" is what makes a retried "AC on" safe.
        self.assertEqual(got["result"], ap.TLM_RESULT_ALREADY)
        self.assertEqual(got["value"], 1)


class TestTelemetryScheduleBlock(unittest.TestCase):
    """Frame 1 byte [3] bits 3..0, plus the schedule frame - section 6.

    Frames pinned as hex, shared byte for byte with
    radiant/tests/src/test_schedule.c: a receiver sizes its receive
    window from the clock accuracy here, so a self-consistently wrong decoder
    would lose packets with no error anywhere.
    """

    # 500 us of listening every 2 s - the plan's example duty - announced by a
    # node with a 32 kHz crystal, at +4 dBm, on the 1 M PHY. The phase is not
    # round on purpose: a phase that happened to be a whole number of anything
    # would hide a packer that had quietly dropped its low bits.
    CANON_SCHED = ap.TlmSchedule(dl_interval=64, dl_phase=12000, dl_dwell=1,
                                 tx_power_dbm=4)
    CANON_SCHED_HEX = "20805dc01a00"

    FIELD = ap.TlmField(id=0x01, type=0x10, page=0x01, bit_offset=0,
                        width_code=7, signed=True, exponent=-2)

    CANON = ap.TlmDescriptor(schema_id=0x2B, period=8182, fields=[FIELD],
                             clock_stated=True,
                             clock_accuracy=ap.TLM_CLK_30PPM,
                             schedule=CANON_SCHED)
    CANON_HEX = ["0003112bf61f3900", "0013000e00000000",
                 "002320805dc01a00", "003301105cfe0100"]

    # The same node with nothing to announce: three frames, and byte for byte
    # what this encoder emitted before the block existed.
    QUIET = ap.TlmDescriptor(schema_id=0x2B, period=8182, fields=[FIELD])
    QUIET_HEX = ["0002112bf61f3900", "0012000000000000", "002201105cfe0100"]

    def test_the_block_is_byte_for_byte_what_the_c_encoder_emits(self):
        body = ap.encode_tlm_schedule(self.CANON_SCHED, False, 30)
        self.assertEqual(body.hex(), self.CANON_SCHED_HEX)

    def test_the_descriptor_set_is_byte_for_byte_what_the_c_encoder_emits(self):
        frames = ap.encode_tlm_descriptor(self.CANON)
        self.assertEqual([f.hex() for f in frames], self.CANON_HEX)
        # The schedule frame is index 2 - between the headers and the fields,
        # so the authentication frame keeps the last slot section 6 promises it.
        self.assertEqual(frames[2][1] >> 4, 2)

    def test_a_node_that_announces_nothing_is_the_node_it_was_before(self):
        """The idle-cost A/B: a node that fills nothing must emit the exact
        frames it did before this feature existed."""
        frames = ap.encode_tlm_descriptor(self.QUIET)
        self.assertEqual([f.hex() for f in frames], self.QUIET_HEX)
        self.assertEqual(frames[1][3] & 0x0F, 0)
        self.assertEqual(self.QUIET.frame_count, 3)
        self.assertEqual(self.QUIET.clock_ppm, 0)

        # Announcing only a clock accuracy costs a nibble and NOT a frame,
        # which is why it lives in frame 1: a sparse asset tag on an RC
        # oscillator announces it without lengthening its descriptor at all.
        tagged = dataclasses.replace(self.QUIET, clock_stated=True,
                                     clock_accuracy=ap.TLM_CLK_UNKNOWN)
        got = ap.encode_tlm_descriptor(tagged)
        self.assertEqual(len(got), len(frames))
        self.assertEqual(tagged.clock_ppm, 500)
        for index, (a, b) in enumerate(zip(got, frames, strict=True)):
            if index == 1:
                a = bytes(a[:3]) + bytes([a[3] & 0xF0]) + bytes(a[4:])
            self.assertEqual(a, b)

    def test_an_all_defaulted_block_is_forty_eight_zero_bits(self):
        # Which is what makes the gate a statement about bytes rather than
        # about intentions - and why the TX power is biased on the wire, since
        # 0 dBm is a real power and cannot double as silence.
        body = ap.encode_tlm_schedule(ap.TlmSchedule())
        self.assertEqual(body, bytes(6))
        got = ap.decode_tlm_schedule(body)
        self.assertEqual(got, ap.TlmSchedule())
        self.assertEqual(got.tx_power_dbm, ap.TLM_TX_POWER_UNSTATED)

    def test_round_trip(self):
        got = ap.decode_tlm_descriptor(ap.encode_tlm_descriptor(self.CANON))
        self.assertEqual(got, self.CANON)
        self.assertEqual(got.clock_ppm, 30)
        got = ap.decode_tlm_descriptor(ap.encode_tlm_descriptor(self.QUIET))
        self.assertEqual(got, self.QUIET)

    def test_the_ladder_is_the_handoff_pages_and_not_a_second_one(self):
        for code, ppm in ap.TLM_CLK_PPM_CEILING.items():
            with self.subTest(code=code):
                nibble = ap.tlm_sched_clk_nibble(code, True)
                self.assertEqual(nibble, ap.TLM_SCHED_CLK_STATED | code)
                self.assertEqual(ap.tlm_sched_clk_ppm(nibble), ppm)
                self.assertEqual(ap.tlm_clock_ppm(code), ppm)

        # THE ONE DISTINCTION THIS BLOCK ADDS. The handoff page's code 0 is the
        # worst case, because only a receiver that already knows something
        # sends that page. A descriptor's zeros are what every pre-block node
        # transmits, so with the stated bit clear they are silence.
        self.assertEqual(ap.tlm_clock_ppm(ap.TLM_CLK_UNKNOWN), 500)
        self.assertEqual(ap.tlm_sched_clk_ppm(0x00), 0)
        self.assertEqual(ap.tlm_sched_clk_ppm(ap.TLM_SCHED_CLK_STATED), 500)
        self.assertEqual(ap.tlm_sched_clk_nibble(ap.TLM_CLK_20PPM, False), 0)

    def test_a_ladder_code_with_nothing_stating_it_is_refused(self):
        # Otherwise the caller and the wire disagree about what was announced.
        with self.assertRaises(ValueError):
            ap.encode_tlm_descriptor(
                dataclasses.replace(self.QUIET,
                                    clock_accuracy=ap.TLM_CLK_50PPM))

    def test_the_shape_of_the_set_is_derived_and_not_announced(self):
        # No presence bit was spent: the count byte and the field count already
        # say whether the schedule frame is there, and a bit that could
        # disagree with the arithmetic would let a node describe a set it did
        # not send.
        frames = [bytearray(f) for f in ap.encode_tlm_descriptor(self.CANON)]
        for f in frames:
            f[1] = (f[1] & 0xF0) | 4      # claim five frames
        with self.assertRaises(ValueError):
            ap.decode_tlm_descriptor([bytes(f) for f in frames])

    def test_the_coding_vocabulary_the_long_range_phase_inherits(self):
        # One rate implemented, one defined and refused, the rest reserved.
        # The kbps figures are what lets a consumer budget a window, which is
        # why "yes" alone was never enough in the registry's LR PHY column.
        self.assertEqual(ap.tlm_sched_coding_kbps(ap.TLM_CODING_NONE), 1000)
        self.assertEqual(ap.tlm_sched_coding_kbps(ap.TLM_CODING_S8), 125)
        self.assertEqual(ap.tlm_sched_coding_kbps(ap.TLM_CODING_S2), 500)
        self.assertEqual(ap.tlm_sched_coding_kbps(7), 0)

        lr = dataclasses.replace(self.CANON_SCHED, coding=ap.TLM_CODING_S8)
        # The long-range flag and the coding rate are two statements about one
        # PHY, so they agree or the block is refused, both ways round.
        with self.assertRaises(ValueError):
            ap.encode_tlm_schedule(lr, False, 30)
        with self.assertRaises(ValueError):
            ap.encode_tlm_schedule(self.CANON_SCHED, True, 30)
        self.assertEqual(len(ap.encode_tlm_schedule(lr, True, 30)), 6)

        # S=2 is defined so a later second rate is a value and not a format
        # break, and refused so nothing announces a rate no code transmits.
        with self.assertRaises(ValueError):
            ap.encode_tlm_schedule(
                dataclasses.replace(lr, coding=ap.TLM_CODING_S2), True, 30)

    def test_a_rate_this_build_cannot_use_still_decodes(self):
        # The forward-compatibility rule applied to a vocabulary field: the
        # rate describes the node, not the layout of these bytes, so a receiver
        # decodes it and then declines the channel rather than rejecting the
        # node.
        s = dataclasses.replace(self.CANON_SCHED, coding=ap.TLM_CODING_S8)
        body = bytearray(ap.encode_tlm_schedule(s, True, 30))
        ap.pack_bits(body, ap.TLM_SCHED_AREA_BITS, ap.TLM_SCHED_CODING_OFF,
                     ap.TLM_SCHED_CODING_W, ap.TLM_CODING_S2)
        got = ap.decode_tlm_schedule(bytes(body), True, 30)
        self.assertEqual(got.coding, ap.TLM_CODING_S2)
        self.assertNotIn(got.coding, ap.TLM_CODING_IMPLEMENTED)

    def test_the_dwell_must_cover_the_clock_error_it_announces(self):
        """The two announcements are not independent.

        A 500 ppm node pointing 1.83 s ahead has drifted a millisecond by the
        time its window opens, so the plan's 500 us dwell is a window only a
        crystal node can offer - and a downlink that silently never works is
        worse than one refused at the encoder.
        """
        s = dataclasses.replace(self.CANON_SCHED, dl_phase=60000)
        self.assertEqual(len(ap.encode_tlm_schedule(s, False, 30)), 6)
        with self.assertRaises(ValueError):
            ap.encode_tlm_schedule(s, False, 500)
        with self.assertRaises(ValueError):
            ap.encode_tlm_schedule(dataclasses.replace(s, dl_dwell=3),
                                   False, 500)
        self.assertEqual(
            len(ap.encode_tlm_schedule(dataclasses.replace(s, dl_dwell=4),
                                       False, 500)), 6)

    def test_tx_power_is_biased_so_that_zero_can_mean_silence(self):
        for dbm in (0, -40, 20, ap.TLM_TX_POWER_UNSTATED):
            with self.subTest(dbm=dbm):
                s = dataclasses.replace(self.CANON_SCHED, tx_power_dbm=dbm)
                got = ap.decode_tlm_schedule(
                    ap.encode_tlm_schedule(s, False, 30), False, 30)
                self.assertEqual(got.tx_power_dbm, dbm)
        with self.assertRaises(ValueError):
            ap.encode_tlm_schedule(
                dataclasses.replace(self.CANON_SCHED, tx_power_dbm=40),
                False, 30)

        # Biased byte 228 is 128 once unbiased, which lands on the sentinel if
        # a receiver narrows before it checks.
        body = bytearray(ap.encode_tlm_schedule(self.CANON_SCHED, False, 30))
        ap.pack_bits(body, ap.TLM_SCHED_AREA_BITS, ap.TLM_SCHED_POWER_OFF,
                     ap.TLM_SCHED_POWER_W, 228)
        with self.assertRaises(ValueError):
            ap.decode_tlm_schedule(bytes(body), False, 30)

    def test_the_next_flag_bits_are_ignored_not_refused(self):
        # Bits 42..47 are the next informational flags (TODO security item
        # 9): a v1 receiver ignores them. Mirrors test_schedule.c.
        body = bytearray(ap.encode_tlm_schedule(self.CANON_SCHED, False, 30))
        want = ap.decode_tlm_schedule(bytes(body), False, 30)
        body[5] |= 0x3F
        self.assertEqual(ap.decode_tlm_schedule(bytes(body), False, 30), want)

    def test_a_window_the_node_does_not_open_carries_no_phase(self):
        with self.assertRaises(ValueError):
            ap.encode_tlm_schedule(ap.TlmSchedule(dl_phase=1))
        with self.assertRaises(ValueError):
            ap.encode_tlm_schedule(ap.TlmSchedule(dl_dwell=2))
        # A phase at or past the interval is a window in the next cycle
        # described as one in this one.
        with self.assertRaises(ValueError):
            ap.encode_tlm_schedule(
                ap.TlmSchedule(dl_interval=32, dl_phase=32768, dl_dwell=1))

    def test_the_listen_window_is_relative_to_the_frame_that_carried_it(self):
        # Two receivers share no time base, so nothing absolute may cross the
        # air. The same rule the sync-handoff page's slot phase follows, and
        # the same arithmetic radiant_profile_sched_listen_at() does in C.
        s = self.CANON_SCHED
        for t_carrier in (0, 1000000, 2 ** 31):
            with self.subTest(t_carrier=t_carrier):
                self.assertEqual(s.listen_at(t_carrier, 0),
                                 t_carrier + 366210)
                self.assertEqual(s.listen_at(t_carrier, 1),
                                 t_carrier + 366210 + 2000000)
        self.assertIsNone(ap.TlmSchedule().listen_at(1000))


class TestTelemetrySyncHandoff(unittest.TestCase):
    """Page 0x12, section 12. The page a RECEIVER sends about a node.

    Frames pinned as hex, shared byte for byte with
    radiant/tests/src/test_handoff.c: this page lets a receiver act on
    parameters it never measured, where a self-consistently wrong decoder
    costs the most.
    """

    # Next slot 5000 counts after frame 1's t_sync, at the 4 Hz ANT+ period.
    CANON = ap.TlmHandoff(device_number=0xB1CE, device_type=0x60,
                          trans_type=0x05, period=8182, phase=5006,
                          clock_accuracy=ap.TLM_CLK_30PPM, counter=0x2A)
    CANON_HEX = ["122a01b1cec00a00", "122a111ff69c7600"]

    def test_the_frames_are_byte_for_byte_what_the_c_encoder_emits(self):
        frames = ap.encode_tlm_handoff(self.CANON)
        self.assertEqual([f.hex() for f in frames], self.CANON_HEX)

    def test_page_number_counter_and_frame_index(self):
        frames = ap.encode_tlm_handoff(self.CANON)
        for index, frame in enumerate(frames):
            self.assertEqual(frame[0], ap.PAGE_TLM_SYNC_HANDOFF)
            # Byte [1] is the counter, NOT the frame index. The index moved to
            # byte [2] so that this page needs no third exception to the
            # section 4 counter invariant.
            self.assertEqual(frame[1], 0x2A)
            self.assertEqual(ap.tlm_handoff_frame_index(frame), (index, 2))

    def test_round_trip(self):
        got = ap.decode_tlm_handoff(ap.encode_tlm_handoff(self.CANON))
        self.assertEqual(got, self.CANON)

    def test_the_two_frames_are_order_insensitive(self):
        # Frame 0 is timeless and frame 1 is self-dating, so a receiver that
        # hears them backwards or a rotation apart has lost nothing but time.
        frames = ap.encode_tlm_handoff(self.CANON)
        self.assertEqual(ap.decode_tlm_handoff(list(reversed(frames))),
                         self.CANON)

    def test_two_frames_of_different_handoffs_are_refused(self):
        a = ap.encode_tlm_handoff(self.CANON)
        b = ap.encode_tlm_handoff(
            dataclasses.replace(self.CANON, counter=0x2B, device_number=1))
        with self.assertRaises(ValueError):
            ap.decode_tlm_handoff([a[0], b[1]])

    def test_an_incomplete_set_is_refused_rather_than_half_applied(self):
        frames = ap.encode_tlm_handoff(self.CANON)
        with self.assertRaises(ValueError):
            ap.decode_tlm_handoff([frames[0]])
        with self.assertRaises(ValueError):
            ap.decode_tlm_handoff([frames[1]])

    def test_every_reserved_field_is_zero(self):
        for frame in ap.encode_tlm_handoff(self.CANON):
            # Byte [7] is tag space, not padding: no RadiANT page may put a
            # field where an authentication tag has to go.
            self.assertEqual(frame[7], 0)
        # Frame 0 bit 31.
        self.assertEqual(
            ap.unpack_bits(ap.encode_tlm_handoff(self.CANON)[0][3:7],
                           ap.TLM_HANDOFF_AREA_BITS, 31, 1), 0)

    def test_a_set_reserved_bit_is_refused_not_ignored(self):
        frames = ap.encode_tlm_handoff(self.CANON)
        broken = bytearray(frames[0])
        broken[6] |= 0x01
        with self.assertRaises(ValueError):
            ap.decode_tlm_handoff([bytes(broken), frames[1]])
        tagged = bytearray(frames[1])
        tagged[7] = 0xFF
        with self.assertRaises(ValueError):
            ap.decode_tlm_handoff([frames[0], bytes(tagged)])

    def test_the_page_has_no_room_for_an_epoch(self):
        """For a hostless node the epoch IS the boot counter, so broadcasting
        it in the clear would fingerprint the device across sessions; all 64
        field bits are already assigned, so there's no space for one to
        quietly occupy."""
        assigned = 16 + 7 + 8 + 1 + 16 + 13 + 3   # who, then when
        self.assertEqual(assigned, 2 * ap.TLM_HANDOFF_AREA_BITS)
        # And the field area genuinely ends where the tag space begins.
        with self.assertRaises(ValueError):
            ap.pack_bits(bytearray(4), ap.TLM_HANDOFF_AREA_BITS, 32, 32, 0)
        # No decoded handoff has anywhere to put one.
        got = ap.decode_tlm_handoff(ap.encode_tlm_handoff(self.CANON))
        self.assertNotIn("epoch",
                         [f.name for f in dataclasses.fields(got)])

    def test_slot_phase_is_relative_to_the_carrying_frame(self):
        # The recipient adds the phase to the t_sync of the frame it heard.
        # Nothing absolute crosses the air, because two receivers share no
        # clock and an absolute instant would be a number from somebody else's.
        h = self.CANON
        for t_carrier in (0, 1, 12345, 2 ** 31):
            with self.subTest(t_carrier=t_carrier):
                self.assertEqual(ap.tlm_handoff_next_slot(h, t_carrier),
                                 t_carrier + 5000)

    def test_phase_resolution_stays_inside_the_guard_window_at_every_period(self):
        # The whole reason phase is a period/8192 FRACTION rather than a count.
        # RADIANT_CHANNEL_GUARD_MAX_US is 400; a round trip must not cost more
        # than that at any period the field can express, or a handed-off
        # channel would open a window the node's slot has already left.
        guard_max_us = 400
        for period in (273, 1024, 8182, 16384, 32768, 65535):
            for phase_counts in (0, 1, period // 3, period - 1):
                with self.subTest(period=period, phase=phase_counts):
                    code = ap.tlm_handoff_phase_encode(phase_counts, period)
                    back = ap.tlm_handoff_phase_counts(code, period)
                    error_us = abs(back - phase_counts) * 1e6 / 32768.0
                    self.assertLess(error_us, guard_max_us)

    def test_a_phase_measured_across_a_slot_boundary_is_reduced_not_refused(self):
        # It is a phase. A caller one period out is not wrong, it is one period
        # out, and refusing would push modular arithmetic to every caller.
        self.assertEqual(ap.tlm_handoff_phase_encode(8182 + 5000, 8182),
                         ap.tlm_handoff_phase_encode(5000, 8182))

    def test_an_asynchronous_node_has_no_slot_to_hand_over(self):
        with self.assertRaises(ValueError):
            ap.encode_tlm_handoff(dataclasses.replace(self.CANON, period=0))
        with self.assertRaises(ValueError):
            ap.tlm_handoff_phase_encode(0, 0)

    def test_the_pairing_bit_is_not_handed_over(self):
        # Device type is 7 bits here because the MSB of the on-air device type
        # field is the pairing bit, which is a property of a search and not of
        # the node.
        with self.assertRaises(ValueError):
            ap.encode_tlm_handoff(dataclasses.replace(self.CANON,
                                                      device_type=0xE0))

    def test_the_clock_accuracy_ladder_is_the_documented_one(self):
        self.assertEqual(
            [ap.tlm_clock_ppm(code) for code in range(8)],
            [500, 250, 150, 100, 75, 50, 30, 20])
        # Code 0 is "not stated", and on no evidence the worst case is the only
        # safe answer.
        self.assertEqual(ap.tlm_clock_ppm(ap.TLM_CLK_UNKNOWN), 500)
        for code in range(8):
            got = ap.decode_tlm_handoff(ap.encode_tlm_handoff(
                dataclasses.replace(self.CANON, clock_accuracy=code)))
            self.assertEqual(got.clock_accuracy, code)

    def test_the_handoff_reproduces_the_parameters_a_sweep_would_have_found(self):
        """The gate, in Python: what crosses the air is what a search result
        carries, minus anything a second receiver could not interpret."""
        got = ap.decode_tlm_handoff(ap.encode_tlm_handoff(self.CANON))
        self.assertEqual(got.device_number, 0xB1CE)
        self.assertEqual(got.device_type, ap.RADIANT_TLM_DEVICE_TYPE)
        self.assertEqual(got.trans_type, ap.RADIANT_TLM_TRANS_TYPE)
        self.assertEqual(got.period, ap.RADIANT_TLM_PERIOD_DEFAULT)
        self.assertEqual(ap.tlm_handoff_next_slot(got, 1_000_000), 1_005_000)


class TestFrequencyMove(unittest.TestCase):
    """Page 0x13, adaptive frequency (RF-7).

    CANON_HEX is shared byte for byte with radiant/tests/src/test_freq.c;
    this page tells a receiver where to point its radio.
    """

    CANON_HEX = "13001a08000000 00".replace(" ", "")

    def test_the_announcement_matches_the_c_suites_canon_bytes(self):
        body = ap.encode_tlm_freq_move(ap.TLM_FREQ_RF_MID, 8)
        self.assertEqual(body.hex(), self.CANON_HEX)

    def test_round_trip(self):
        got = ap.decode_tlm_freq_move(bytes.fromhex(self.CANON_HEX))
        self.assertEqual(got["target"], ap.TLM_FREQ_RF_MID)
        self.assertEqual(got["countdown"], 8)
        # Eight units is K = 64 messages, and the two constants have to keep
        # agreeing or a receiver retunes eight times too early.
        self.assertEqual(got["messages"], ap.TLM_FREQ_K_DEFAULT)

    def test_the_candidate_set_is_bles_advertising_placement(self):
        # The megahertz rather than the indices: 2/26/80 is only meaningful as
        # 2402, 2426 and 2480 MHz, which is where they sit relative to the three
        # non-overlapping Wi-Fi channels. An index typo would still be three
        # plausible small numbers.
        self.assertEqual([2400 + rf for rf in ap.TLM_FREQ_DEFAULTS],
                         [2402, 2426, 2480])
        # And 2457 MHz is what the phase exists to leave.
        self.assertEqual(2400 + ap.TLM_FREQ_RF_HOME, 2457)
        self.assertNotIn(ap.TLM_FREQ_RF_HOME, ap.TLM_FREQ_DEFAULTS)

    def test_a_reserved_byte_that_is_not_zero_is_refused(self):
        # Fail CLOSED, unlike a descriptor information flag: an unknown field
        # here is not something to ignore.
        for i in range(4, 8):
            body = bytearray(bytes.fromhex(self.CANON_HEX))
            body[i] = 1
            with self.assertRaises(ValueError):
                ap.decode_tlm_freq_move(bytes(body))

    def test_a_countdown_of_zero_and_an_index_out_of_range_are_refused(self):
        with self.assertRaises(ValueError):
            ap.encode_tlm_freq_move(ap.TLM_FREQ_RF_MID, 0)
        with self.assertRaises(ValueError):
            ap.encode_tlm_freq_move(ap.RADIANT_TLM_RF_INDEX_MAX + 1, 8)

        body = bytearray(bytes.fromhex(self.CANON_HEX))
        body[3] = 0
        with self.assertRaises(ValueError):
            ap.decode_tlm_freq_move(bytes(body))
        body = bytearray(bytes.fromhex(self.CANON_HEX))
        body[2] = ap.RADIANT_TLM_RF_INDEX_MAX + 1
        with self.assertRaises(ValueError):
            ap.decode_tlm_freq_move(bytes(body))

    def test_the_countdown_terminates_rather_than_walking_away(self):
        """The regression the C suite pins, in the mirror: a re-anchor applied
        one announcement too many pushes the target past the move itself
        forever, reading on a bench as a silent "adaptive frequency does not
        work"."""
        move_at = ap.TLM_FREQ_K_DEFAULT
        msgs = 0
        moved_at = None
        while msgs < 4 * ap.TLM_FREQ_K_DEFAULT:
            after = msgs + 1
            # The last slot before the move is not announced - see
            # radiant_profile_freq.c's claim().
            if msgs % ap.TLM_FREQ_ANNOUNCE_EVERY == 0 and move_at > after:
                _, move_at = ap.tlm_freq_countdown(move_at, after)
            msgs = after
            if msgs >= move_at:
                moved_at = msgs
                break

        self.assertIsNotNone(moved_at, "the node never moved")
        self.assertGreaterEqual(moved_at, ap.TLM_FREQ_K_DEFAULT)
        self.assertLessEqual(moved_at,
                             ap.TLM_FREQ_K_DEFAULT + ap.TLM_FREQ_UNIT)

    def test_a_receiver_holding_an_older_copy_retunes_early_never_late(self):
        # Early costs the tail of the old channel; late costs the head of the
        # new one, and the head is where the descriptor is.
        move_at = ap.TLM_FREQ_K_DEFAULT
        heard = []
        msgs = 0
        while msgs < ap.TLM_FREQ_K_DEFAULT:
            after = msgs + 1
            if msgs % ap.TLM_FREQ_ANNOUNCE_EVERY == 0 and move_at > after:
                c, move_at = ap.tlm_freq_countdown(move_at, after)
                heard.append(after + c * ap.TLM_FREQ_UNIT)
            msgs = after

        for computed in heard:
            self.assertLessEqual(computed, move_at)
            self.assertGreaterEqual(computed,
                                    move_at - (ap.TLM_FREQ_UNIT - 1))

    def test_selection_needs_evidence_for_where_we_already_are(self):
        # A quiet candidate is not evidence that here is loud.
        self.assertIsNone(ap.tlm_freq_select(
            ap.TLM_FREQ_RF_HOME, {ap.TLM_FREQ_RF_MID: (-100, -104)}))

    def test_selection_picks_the_quietest_candidate_past_the_margin(self):
        ev = {
            ap.TLM_FREQ_RF_HOME: (-70, -100),
            ap.TLM_FREQ_RF_LOW: (-84, -102),
            ap.TLM_FREQ_RF_MID: (-96, -104),
            ap.TLM_FREQ_RF_HIGH: (-88, -103),
        }
        self.assertEqual(ap.tlm_freq_select(ap.TLM_FREQ_RF_HOME, ev),
                         ap.TLM_FREQ_RF_MID)

    def test_a_candidate_inside_the_margin_is_not_worth_moving_to(self):
        ev = {ap.TLM_FREQ_RF_HOME: (-90, -100), ap.TLM_FREQ_RF_MID: (-95, -104)}
        self.assertIsNone(ap.tlm_freq_select(ap.TLM_FREQ_RF_HOME, ev))
        # Exactly the margin qualifies: the rule is "at least this much
        # quieter", and a boundary meaning one thing in the comment and another
        # in the code is why this is a test rather than an inspection.
        ev[ap.TLM_FREQ_RF_MID] = (-90 - ap.TLM_FREQ_MARGIN_DB, -104)
        self.assertEqual(ap.tlm_freq_select(ap.TLM_FREQ_RF_HOME, ev),
                         ap.TLM_FREQ_RF_MID)

    def test_selection_is_deterministic_under_a_tie(self):
        # Two receivers with the same evidence must recommend the same index or
        # a node takes whichever asked last.
        ev = {
            ap.TLM_FREQ_RF_HOME: (-70, -100),
            ap.TLM_FREQ_RF_HIGH: (-96, -104),
            ap.TLM_FREQ_RF_MID: (-96, -104),
        }
        self.assertEqual(ap.tlm_freq_select(ap.TLM_FREQ_RF_HOME, ev),
                         ap.TLM_FREQ_RF_MID)

    def test_the_retry_list_is_bounded_and_ends_at_home(self):
        plain = ap.tlm_freq_reacquire_order()
        self.assertEqual(plain[-1], ap.TLM_FREQ_RF_HOME)
        self.assertEqual(len(plain), len(ap.TLM_FREQ_DEFAULTS) + 1)

        told = ap.tlm_freq_reacquire_order(ap.TLM_FREQ_RF_MID)
        self.assertEqual(told[0], ap.TLM_FREQ_RF_MID)
        self.assertEqual(told[-1], ap.TLM_FREQ_RF_HOME)
        # Deduplicated: an entry listed twice is a window spent twice.
        self.assertEqual(len(told), len(set(told)))
        self.assertLessEqual(len(told), len(ap.TLM_FREQ_DEFAULTS) + 2)


class TestAgainstTheAerosenseDecoders(unittest.TestCase):
    """Reference results the C code in zephyr_aerosense/src/ant must match.

    These are the numbers the replay tests over there are checked against, so
    a change to either side that moves them shows up as a failure here first.
    """

    def test_aerosense_torque_formula_is_this_one(self):
        # ant_power_rx.c computes delta_torque * 2*pi * 64 / delta_period.
        d_torque, d_period = 382, 1536
        theirs = d_torque * (2.0 * math.pi * 64.0) / d_period
        self.assertAlmostEqual(ap.power_from_torque(d_torque, d_period),
                               theirs, places=9)

    def test_pages_11_and_12_are_independent_series(self):
        # Write-back item 1: a sensor that emits both pages advances two
        # unrelated accumulator sets. Interleaving them into one baseline
        # produces a delta between series, which is what this shows.
        wheel = [(1000, 2000), (1500, 2100)]     # (acc_period, acc_torque)
        crank = [(50000, 60000), (50500, 60100)]

        shared_delta = ap.delta_u16(crank[0][1], wheel[0][1])
        correct_delta = ap.delta_u16(wheel[1][1], wheel[0][1])
        self.assertNotEqual(shared_delta, correct_delta)
        self.assertEqual(correct_delta, 100)


class TestSdmMaster(unittest.TestCase):
    """ap.SdmMaster mirrors radiant_profile_sdm_next(); same cases as
    radiant/tests/src/test_profile_sdm.c."""

    COMMON = {0x50: bytes([0x50]) + bytes(7), 0x51: bytes([0x51]) + bytes(7)}
    CAPS = ap.SDM_CAP_SPEED

    @staticmethod
    def encode(page: int) -> bytes:
        return bytes([page]) + bytes(7)

    def run_pages(self, m, n: int) -> list:
        return [m.next(self.encode)[0] for _ in range(n)]

    def test_interleave_and_common_pair(self):
        m = ap.SdmMaster(self.CAPS | ap.SDM_CAP_CALORIES, self.COMMON)
        pages = self.run_pages(m, 2 * ap.SDM_CYCLE)
        for g in range(16):
            x = 0x03 if g % 2 else 0x02
            self.assertEqual(pages[4 * g:4 * g + 4], [1, 1, x, x], g)
        self.assertEqual(pages[64:66], [0x50, 0x50])
        self.assertEqual(pages[66:70], [1, 1, 2, 2])
        self.assertEqual(pages[130:132], [0x51, 0x51])
        # A 2 Hz receiver on either phase hears both common pages.
        for phase in (0, 1):
            heard = set(pages[phase::2])
            self.assertTrue({0x50, 0x51} <= heard, phase)

    def test_no_page_3_without_a_calorie_figure(self):
        m = ap.SdmMaster(self.CAPS, self.COMMON)
        pages = self.run_pages(m, 4 * ap.SDM_CYCLE)
        self.assertNotIn(0x03, pages)
        self.assertEqual(pages.count(0x02), 4 * 16 * 2)

    def test_on_request_takes_one_x_pair(self):
        m = ap.SdmMaster(self.CAPS, self.COMMON)
        self.assertTrue(m.request(ap.PAGE_SDM_CAPABILITIES, 2))
        self.assertFalse(m.request(ap.PAGE_SDM_DEFAULT, 1))
        pages = self.run_pages(m, 16)
        self.assertEqual(pages[2:4], [0x16, 0x16])
        self.assertEqual(pages.count(0x16), 2)
        self.assertEqual(pages.count(0x01), 8)
        # Landing between slots 2 and 3: waits for the next pair.
        m = ap.SdmMaster(self.CAPS, self.COMMON)
        pages = self.run_pages(m, 3)
        m.request(ap.PAGE_SDM_CAPABILITIES, 2)
        pages += self.run_pages(m, 13)
        self.assertNotEqual(pages[3], 0x16)
        self.assertEqual(pages[6:8], [0x16, 0x16])
        # The same when an older request holds the pair.
        m = ap.SdmMaster(self.CAPS, self.COMMON)
        m.request(ap.PAGE_SDM_CAPABILITIES, 2)
        pages = self.run_pages(m, 3)
        self.assertEqual(pages[2], 0x16)
        m.request(ap.PAGE_SDM_SUMMARY, 2)
        pages += self.run_pages(m, 13)
        self.assertEqual(pages[3], 0x02)
        self.assertEqual(pages[6:8], [0x10, 0x10])

    def test_page_70_count_and_validation(self):
        m = ap.SdmMaster(self.CAPS, self.COMMON)
        self.assertTrue(m.rx(ap.encode_common_70(0x16, count=2)))
        self.assertEqual(self.run_pages(m, 16).count(0x16), 2)
        self.assertTrue(m.rx(ap.encode_common_70(0x16, count=0, acked=True)))
        self.assertEqual(m.req_left, ap.SDM_REQUEST_UNTIL_ACK_MAX)
        self.assertFalse(m.rx(ap.encode_common_70(0x16, count=0)))
        self.assertFalse(m.rx(ap.encode_common_70(ap.PAGE_SDM_DEFAULT, 1)))
        bad_type = bytearray(ap.encode_common_70(0x10, 1))
        bad_type[7] = 0x02
        self.assertFalse(m.rx(bytes(bad_type)))

    def next_reply(self, m, ack: bool, limit: int = 16):
        """(index, acked) of the next page-22 copy, reporting `ack` for it."""
        for i in range(limit):
            page = m.next(self.encode)[0]
            if page != 0x16:
                self.assertFalse(m.reply_acked)
                continue
            acked = m.reply_acked
            m.reply_result(ack)
            return i, acked
        return None, None

    def test_acknowledged_reply(self):
        m = ap.SdmMaster(self.CAPS, self.COMMON)
        m.rx(ap.encode_common_70(0x16, count=2, acked=True))
        got = [self.next_reply(m, True) for _ in range(3)]
        self.assertEqual(got, [(2, True), (0, True), (None, None)])
        # 0x80: three failures, then a success at slot 3 ends it.
        m = ap.SdmMaster(self.CAPS, self.COMMON)
        m.rx(ap.encode_common_70(0x16, count=0, acked=True))
        self.assertEqual([self.next_reply(m, False)[0] for _ in range(3)],
                         [2, 0, 2])
        self.assertEqual(self.next_reply(m, True), (0, True))
        self.assertEqual(self.next_reply(m, True, 64), (None, None))
        # Success at slot 2: slot 3 is page 2 again.
        m = ap.SdmMaster(self.CAPS, self.COMMON)
        m.rx(ap.encode_common_70(0x16, count=0, acked=True))
        self.assertEqual(self.next_reply(m, True), (2, True))
        self.assertEqual(m.next(self.encode)[0], 0x02)
        # A display that never acknowledges: bounded.
        m = ap.SdmMaster(self.CAPS, self.COMMON)
        m.rx(ap.encode_common_70(0x16, count=0, acked=True))
        n = 0
        while self.next_reply(m, False)[0] is not None:
            n += 1
        self.assertEqual(n, ap.SDM_REQUEST_UNTIL_ACK_MAX)
        # A new request is not cancelled by the old copy's success.
        m = ap.SdmMaster(self.CAPS, self.COMMON)
        m.rx(ap.encode_common_70(0x16, count=0, acked=True))
        self.run_pages(m, 3)
        self.assertTrue(m.reply_acked)
        m.rx(ap.encode_common_70(0x16, count=0, acked=True))
        m.reply_result(True)
        self.assertEqual(m.req_left, ap.SDM_REQUEST_UNTIL_ACK_MAX)



class TestLightMaster(unittest.TestCase):
    """ap.LightMaster, the mirror of radiant_light_master.c: the same cases
    as radiant/tests/src/test_light_master.c, with the same Edge frames."""

    CONNECT_MAIN = bytes([0x21, 0x01, 0x01, 0x04, 0x58, 0x8A, 0x64, 0x76])
    CONNECT_SEC = bytes([0x21, 0x02, 0xFF, 0x04, 0x58, 0x8A, 0x64, 0x76])
    SET_1 = bytes([0x22, 0x01, 0x28, 0x80, 0x04, 0x10, 0x12, 0xFF])
    SET_2 = bytes([0x22, 0x02, 0x28, 0x81, 0x04, 0x10, 0x12, 0xFF])
    OFF_ALL = bytes([0x22, 0x00, 0xF8, 0x84, 0x04, 0x10, 0x01, 0xFF])
    STD = (1 << 1) | (1 << 4) | (1 << 6) | (1 << 7) | (1 << 10)

    def tail(self, **kw):
        args = dict(battery=2, intensity_capable=True, manufacturer_id=255,
                    model_number=1, serial_number=0x12345678,
                    device_number=25738, trans_type=0x75)
        args.update(kw)
        return ap.LightMaster(2, self.STD, **args)

    @staticmethod
    def settings(base: bytes, mode: int, beam: int = 2, index=None) -> bytes:
        b = bytearray(base)
        b[6] = (mode << 2) | beam
        if index is not None:
            b[1] = index
        return bytes(b)

    def off_case(self, steady_only):
        std, beacon = (1 << 1, False) if steady_only else (self.STD, True)
        return ap.LightMaster(2, std, beacon_modes=beacon, battery=2,
                              device_number=25738, trans_type=0x75, initial_mode=1)

    def test_beam_off_and_the_mode_number(self):
        for steady_only, mode, has in ((False, 8, False), (False, 0, True),
                                       (False, 1, True), (True, 6, False),
                                       (True, 0, True), (True, 1, True)):
            with self.subTest(steady_only=steady_only, mode=mode):
                m = self.off_case(steady_only)
                seq = m.seq
                self.assertEqual(m.rx(self.settings(self.OFF_ALL, mode, beam=1)), has)
                self.assertEqual((m.mode, m.seq), (0, 0x84) if has else (1, seq))

    def test_beam_off_forwarded_to_a_steady_secondary(self):
        for mode in (6, 0, 1):
            with self.subTest(mode=mode):
                has = mode != 6
                main = self.tail()
                self.assertTrue(main.rx(self.CONNECT_MAIN))
                m = self.off_case(True)
                self.assertTrue(m.rx(self.CONNECT_SEC))
                seq = m.seq
                self.assertTrue(main.rx(self.settings(self.OFF_ALL, mode, beam=1)))
                body, _ = main.next_shared()
                self.assertEqual(m.rx_shared(body), has)
                self.assertEqual((m.mode, m.seq), (0, 0x84) if has else (1, seq))

    def test_unconnected_pattern(self):
        m = self.tail()
        pages = [m.next()[0] for _ in range(12)]
        self.assertEqual(pages, [1, 2, 80, 81] * 3)
        caps = ap.decode_lgt_caps(m._page2())
        self.assertEqual(caps["n_modes"], 7)
        self.assertIsNone(m.action())

    def test_edge_connect_makes_a_main_light(self):
        m = self.tail()
        self.assertTrue(m.rx(self.CONNECT_MAIN))
        self.assertEqual(m.action(), (ap.LGT_ACT_OPEN_SHARED_MASTER, 25738, 0x76))
        self.assertIsNone(m.action())
        for _ in range(3):
            s = ap.decode_lgt_state(m.next())
            self.assertEqual((s["light_index"], s["seq"], s["mode"]), (1, 4, 1))
        self.assertEqual(len(m.applied), 1)

    def test_edge_connect_makes_a_secondary(self):
        m = self.tail()
        self.assertIsNone(m.next_shared())
        self.assertTrue(m.rx(self.CONNECT_SEC))
        self.assertEqual(m.action(), (ap.LGT_ACT_OPEN_SHARED_SLAVE, 25738, 0x76))
        body, acked = m.next_shared()
        self.assertEqual(body[:2], bytes([2, 1]))
        self.assertFalse(acked)

    def test_connected_light_keeps_its_index(self):
        m = self.tail()
        m.rx(self.CONNECT_MAIN)
        self.assertFalse(m.rx(bytes([0x21, 3]) + self.CONNECT_SEC[2:]))
        self.assertFalse(m.rx(bytes([0x21, 0xFF]) + self.CONNECT_MAIN[2:]))
        self.assertEqual(m.index, 1)
        m2 = self.tail()
        self.assertFalse(m2.rx(self.CONNECT_SEC[:5] + bytes([0, 0, 0x76])))
        self.assertEqual(m2.role, ap.LGT_UNCONNECTED)

    def test_edge_settings_through_a_main_light(self):
        m = self.tail()
        m.rx(self.CONNECT_MAIN)
        self.assertTrue(m.rx(self.SET_1))
        self.assertEqual((m.mode, m.high_beam), (4, False))
        self.assertEqual(ap.decode_lgt_state(m.next())["seq"], 0x80)
        self.assertTrue(m.rx(self.SET_2))
        body, acked = m.next_shared()
        self.assertTrue(acked)
        self.assertEqual(body[:2], bytes([2, ap.PAGE_LGT_SETTINGS]))
        self.assertEqual(m.seq, 0x81)
        self.assertTrue(m.rx(self.OFF_ALL))
        self.assertEqual(m.mode, 0)
        for _ in range(2):
            body, acked = m.next_shared()
            self.assertFalse(acked)
            self.assertEqual(body[:2], bytes([0, ap.PAGE_LGT_SETTINGS]))
        self.assertEqual(m.seq, 0x84)

    def test_unsupported_mode_is_ignored(self):
        m = self.tail()
        hazard = self.settings(self.SET_1, 14, index=0)
        self.assertFalse(m.rx(hazard))
        self.assertEqual((m.seq, m.mode), (ap.LGT_SEQ_UNINIT, 0))
        other = bytearray(self.settings(self.SET_1, 1, index=0))
        other[2] = 0 << 4               # headlight
        self.assertTrue(m.rx(bytes(other)))
        self.assertEqual((m.mode, m.seq), (0, 0x80))

    def test_controller_timeout_boundary(self):
        m = self.tail()
        m.rx(self.CONNECT_MAIN)
        m.action()
        for _ in range(ap.LGT_CONTROLLER_TIMEOUT_MSGS):
            m.next()
        self.assertEqual(m.role, ap.LGT_MAIN)
        body = m.next()
        self.assertEqual((m.role, body[0], body[1]), (ap.LGT_UNCONNECTED, 1, 0))
        for _ in range(4):
            self.assertIsNone(m.action())
            body, _ = m.next_shared()
            self.assertEqual(body[:2], bytes([0, ap.PAGE_LGT_DISCONNECT]))
        self.assertIsNone(m.action(), "closed with the fourth still to go out")
        self.assertIsNone(m.next_shared())
        self.assertEqual(m.action()[0], ap.LGT_ACT_CLOSE_SHARED)
        self.assertIsNone(m.next_shared())
        m = self.tail()
        m.rx(self.CONNECT_MAIN)
        for _ in range(ap.LGT_CONTROLLER_TIMEOUT_MSGS):
            m.next()
        self.assertTrue(m.rx(ap.encode_lgt_main_id(25738, 0x75)))
        m.next()
        self.assertEqual(m.role, ap.LGT_MAIN)

    def test_request_for_the_beacon_description(self):
        m = self.tail()
        self.assertTrue(m.rx(ap.encode_lgt_request(0xFF, 5, ap.LGT_MODE_BEACON, 0x80)))
        for _ in range(2):
            body = m.next()
            self.assertEqual(ap.decode_lgt_mode(body)["mode"], ap.LGT_MODE_BEACON)
        self.assertEqual(m.next()[0], 1)
        self.assertFalse(m.rx(ap.encode_lgt_request(5, 1, 0xFF, 0x02)))
        self.assertFalse(m.rx(ap.encode_lgt_request(0xFF, 5, 50, 0x02)))

    def test_beacon_descriptions(self):
        m = self.tail()
        d = ap.decode_lgt_mode(m._mode_page(ap.LGT_MODE_BEACON))
        self.assertEqual((d["pattern"], d["segment_10ms"]), (ap.LGT_PATTERN_DEFINED, 10))
        self.assertEqual(d["seg"][:10], [0] * 9 + [3])
        self.assertEqual(ap.lgt_mode_segments(d["seg"]), 10)
        d = ap.decode_lgt_mode(m._mode_page(ap.LGT_MODE_BEACON_STEADY))
        self.assertEqual((d["seg"][0], d["seg"][9]), (1, 3))
        head = ap.LightMaster(0, self.STD)
        self.assertEqual(ap.decode_lgt_mode(head._mode_page(63))["seg"][9], 2)
        self.assertIsNone(ap.LightMaster(0, self.STD, beacon_modes=False).mode_desc(63))

    def test_pattern_clock_levels(self):
        m = self.tail(initial_mode=6)
        self.assertEqual(m.level(0), (0, 0))
        self.assertEqual(m.level(499999)[0], 0)
        self.assertEqual(m.level(500000), (3, 1))
        self.assertEqual(m.level(1000000)[0], 0)
        m = self.tail(initial_mode=63)
        self.assertEqual(m.level(899999)[0], 0)
        self.assertEqual(m.level(900000)[0], 3)
        for _ in range(8):
            m.tick()
        self.assertEqual(m.level(0)[0], 3)
        self.assertEqual(m.level(3000)[0], 0)
        self.assertEqual(m.level(903000)[0], 3)
        # As the C case: one flash a period, 60-240 a minute, and a period
        # that divides the 2 s cycle.
        for mode in (6, 7, 62, 63):
            d = m.mode_desc(mode)
            segs = d["seg"][:ap.lgt_mode_segments(d["seg"])]
            period_ms = d["segment_10ms"] * 10 * len(segs)
            self.assertEqual(sum(s > segs[i - 1] for i, s in enumerate(segs)), 1, mode)
            self.assertTrue(60 <= 60000 / period_ms <= 240, (mode, period_ms))
            self.assertEqual(2000 % period_ms, 0, mode)

    def test_init_validation_and_battery(self):
        for kw in (dict(battery=0), dict(battery=8), dict(beacon_level=4),
                   dict(device_number=0)):
            with self.assertRaises(ValueError, msg=kw):
                self.tail(**kw)
        m = self.tail()
        m.set_battery(0)
        self.assertEqual(m.battery, 2)
        m.set_battery(4)
        self.assertEqual(m.battery, 4)

    def connect_main(self, m, n):
        self.assertTrue(m.rx(bytes([0x21, 1, n]) + self.CONNECT_MAIN[3:]))

    @staticmethod
    def light_settings(index, sub, byte5, mode, adj):
        return bytes([0x22, index, 0x20 | sub, 0x90, 4, byte5, mode << 2, adj])

    def test_main_network_grows_and_forwards_connect(self):
        m = self.tail()
        self.connect_main(m, 1)
        self.assertEqual(m.action()[0], ap.LGT_ACT_OPEN_SHARED_MASTER)
        body, acked = m.next_shared()
        self.assertEqual(body[0], 2)
        self.assertFalse(acked)
        self.connect_main(m, 2)
        self.assertIsNone(m.action())
        self.assertEqual([s[0] for s in m.secondaries], [2, 3])
        self.assertFalse(m.rx(self.CONNECT_MAIN))
        m.next_shared()  # the second poll of light 2
        self.assertTrue(m.rx(bytes([0x21, 3]) + self.CONNECT_SEC[2:]))
        body, acked = m.next_shared()
        self.assertTrue(acked)
        self.assertEqual(body[:2], bytes([3, ap.PAGE_LGT_CONNECT]))
        self.assertFalse(m.rx(bytes([0x21, 5]) + self.CONNECT_SEC[2:]))

    def test_connect_waits_for_the_disconnect_window(self):
        m = self.tail()
        self.connect_main(m, 1)
        m.action()
        self.assertTrue(m.rx(ap.encode_lgt_disconnect(0, 4)))
        self.assertFalse(m.rx(self.CONNECT_MAIN))
        for _ in range(ap.LGT_DISCONNECT_REPEATS):
            self.assertIsNotNone(m.next_shared())
        self.assertFalse(m.rx(self.CONNECT_MAIN), "the last has not gone out")
        self.assertIsNone(m.next_shared())
        self.assertEqual(m.action()[0], ap.LGT_ACT_CLOSE_SHARED)
        self.assertTrue(m.rx(self.CONNECT_MAIN))
        self.assertEqual(m.action()[0], ap.LGT_ACT_OPEN_SHARED_MASTER)

    def test_disconnected_secondary_is_not_polled(self):
        m = self.tail()
        self.connect_main(m, 2)
        m.action()
        self.assertTrue(m.rx(ap.encode_lgt_disconnect(2, 4)))
        body, acked = m.next_shared()
        self.assertTrue(acked)
        self.assertEqual(body[0], 2)
        for _ in range(24):
            body, _ = m.next_shared()
            if body[1] == ap.PAGE_COMMON_REQUEST:
                self.assertEqual(body[0], 3)
        self.assertTrue(m.rx(ap.encode_lgt_disconnect(3, 4)))
        m.next_shared()
        for _ in range(12):
            self.assertIsNotNone(ap.decode_lgt_phase(m.next_shared()[0]))

    # -- the network clock (radiant/tests/src/test_light_master.c) --
    @staticmethod
    def net_count(m):
        return (m.tick_n - m.phase_origin) & 0xFFFF

    @staticmethod
    def net_msg(main, secs, body):
        """One shared message in the header's order: each secondary counts
        it, then takes the frame if addressed to it or to all; the main
        ticks on its EVENT_TX and builds the next."""
        for s in secs:
            s.tick()
            if body[0] in (0, s.index):
                s.rx_shared(body)
        main.tick()
        return main.next_shared()[0]

    def join(self, m, index):
        self.assertTrue(m.rx(bytes([0x21, index]) + self.CONNECT_SEC[2:]))
        self.assertEqual(m.action()[0], ap.LGT_ACT_OPEN_SHARED_SLAVE)

    def set_mode(self, m, index, mode):
        self.assertTrue(m.rx(self.settings(self.OFF_ALL, mode, beam=0, index=index)))

    def test_phase_marker_aligns_a_secondary(self):
        main, sec = self.tail(), self.tail()
        self.connect_main(main, 1)
        main.action()
        self.join(sec, 2)
        self.set_mode(main, 1, 63)
        for _ in range(3):
            main.tick()
        for _ in range(8):
            sec.tick()
        self.set_mode(sec, 0, 63)
        self.assertNotEqual(self.net_count(main), self.net_count(sec))
        body, marker = main.next_shared()[0], None
        for _ in range(16):
            ph = ap.decode_lgt_phase(body)
            if ph is not None:
                marker = body
                self.assertEqual((ph["mode"], ph["sync_off"], ph["sub"]), (63, False, 0))
            body = self.net_msg(main, [sec], body)
            if marker:
                break
        self.assertIsNotNone(marker)
        self.assertEqual(self.net_count(main), self.net_count(sec))
        for us in range(0, 1000000, 50000):
            self.assertEqual(main.level(us), sec.level(us))
        self.assertIsNone(ap.decode_lgt_phase(marker[:2] + b"\x00" + marker[3:]))
        with self.assertRaises(ValueError):
            ap.encode_lgt_phase(64, 0)

    def test_phase_marker_layout(self):
        body = ap.encode_lgt_phase(63, 0x1234, True, 0x80)
        self.assertEqual(body, bytes([0x00, 0xF8, 0x52, 0x01, 0xBF, 0x34, 0x12, 0x80]))
        self.assertEqual(ap.decode_lgt_phase(body[:4] + b"\x7F" + body[5:]),
                         {"mode": 63, "sync_off": False, "net_count": 0x1234, "sub": 0x80})
        self.assertIsNone(ap.decode_lgt_phase(body[:3] + b"\x02" + body[4:]))
        d = ap.decode(body, ap.LGT_SHARED_DEVICE_TYPE)
        self.assertEqual((d["page"], d["net_count"], d["sync_off"]), (0xF8, 0x1234, True))

    def test_marker_carries_its_own_message_count(self):
        m = self.tail()
        self.connect_main(m, 1)
        m.action()
        for _ in range(5):
            m.tick()
        body, found = m.next_shared()[0], 0
        for _ in range(40):
            ph = ap.decode_lgt_phase(body)
            if ph is not None:
                self.assertEqual(ph["net_count"], (self.net_count(m) + 1) & 0xFFFF)
            body = self.net_msg(m, [], body)
            if ph is not None:
                self.assertEqual(self.net_count(m), ph["net_count"])
                found += 1
        self.assertGreaterEqual(found, 4)

    def head(self, **kw):
        return ap.LightMaster(0, self.STD, battery=2, manufacturer_id=1,
                              device_number=4001, **kw)

    def dim(self, **kw):
        odd = dict(pattern=ap.LGT_PATTERN_DEFINED, segment_10ms=30, seg=(0, 3))
        return ap.LightMaster(2, self.STD, battery=2, beacon_level=1, custom=[odd],
                              manufacturer_id=70, device_number=4002, **kw)

    def test_steady_main_keeps_flashing_secondaries_in_step(self):
        main, s2, s3 = self.head(initial_mode=1), self.tail(), self.dim()
        self.connect_main(main, 2)
        main.action()
        self.join(s2, 2)
        self.join(s3, 3)
        for _ in range(5):
            s2.tick()
        for _ in range(11):
            s3.tick()
        self.assertNotEqual(self.net_count(s2), self.net_count(s3))
        body = main.next_shared()[0]
        for i in range(24):
            if i == 2:
                self.set_mode(s2, 0, 6)
            if i == 13:
                self.set_mode(s3, 0, 6)
            body = self.net_msg(main, [s2, s3], body)
        self.assertEqual(self.net_count(s2), self.net_count(main))
        self.assertEqual(self.net_count(s3), self.net_count(main))
        self.set_mode(main, 1, 6)
        for _ in range(20):
            for us in range(0, 124000, 4000):
                self.assertEqual(s2.level(us)[0], main.level(us)[0])
                self.assertEqual(s3.level(us)[0], main.level(us)[0])
            body = self.net_msg(main, [s2, s3], body)

    def test_makers_share_edges_in_shared_modes(self):
        main, s2, s3 = self.tail(), self.head(), self.dim()
        self.connect_main(main, 2)
        main.action()
        self.join(s2, 2)
        self.join(s3, 3)
        for _ in range(5):
            s2.tick()
        for _ in range(11):
            s3.tick()
        self.assertNotEqual(self.net_count(s2), self.net_count(s3))
        body = main.next_shared()[0]
        for mode in (6, 7, 63):
            self.set_mode(s3, 0, 61)
            for i in range(20):
                if i == 1:
                    self.set_mode(s2, 0, mode)
                elif i == 6:
                    self.set_mode(s3, 0, mode)
                elif i == 11:
                    self.set_mode(main, 1, mode)
                body = self.net_msg(main, [s2, s3], body)
            for _ in range(17):
                for us in range(0, 124000, 2000):
                    on = main.level(us)[0] != 0
                    self.assertEqual(s2.level(us)[0] != 0, on, (mode, us))
                    self.assertEqual(s3.level(us)[0] != 0, on, (mode, us))
                body = self.net_msg(main, [s2, s3], body)

    def test_custom_63_without_beacon_modes(self):
        odd = dict(pattern=ap.LGT_PATTERN_DEFINED, segment_10ms=30, seg=(0, 0, 3))
        m = ap.LightMaster(2, self.STD, battery=2, beacon_modes=False, custom=[odd])
        self.assertEqual(m.mode_desc(63)["segment_10ms"], 30)
        self.assertIsNone(m.mode_desc(62))
        m.mode = 63
        self.assertEqual(m.level(610000)[0], 3)

    def test_mode_change_keeps_the_network_phase(self):
        m = self.tail()
        for _ in range(3):
            m.tick()
        self.set_mode(m, 0, 6)
        self.assertEqual(self.net_count(m), 0)
        self.assertEqual(m.level(0)[0], 0)
        m = self.tail()
        self.connect_main(m, 1)
        m.action()
        for _ in range(3):
            m.tick()
        self.set_mode(m, 1, 6)
        self.assertEqual((self.net_count(m), m.mode_start), (3, 3))
        m = self.tail()
        self.connect_main(m, 0)
        for _ in range(3):
            m.tick()
        self.set_mode(m, 1, 6)
        self.assertEqual(self.net_count(m), 0, "a main alone restarts")

    def test_turn_signal_cancels_four_seconds_after_its_change(self):
        m = self.tail()
        self.connect_main(m, 1)
        m.action()
        self.set_mode(m, 1, 1)
        for _ in range(100):
            m.tick()
        self.set_mode(m, 1, 10)
        for _ in range(32):
            m.tick()
        self.assertEqual(m.mode, 10)
        m.tick()
        self.assertEqual((m.mode, self.net_count(m)), (1, 133))

    def test_patterns_run_on_across_the_count_wrap(self):
        m = self.tail()
        for mode in (6, 7, 10, 63, 62):
            m.mode = mode
            d = m.mode_desc(mode)
            seg_us = d["segment_10ms"] * 10000
            period = seg_us * ap.lgt_mode_segments(d["seg"])
            for k in range(65520, 65560):
                m.tick_n, m.phase_origin = k + 0x01000000, 0x01000000
                for us in range(1000, 124000, 10000):
                    pos = (k * 4084000000 // 32768 + us) % period
                    self.assertEqual(m.level(us)[0], d["seg"][pos // seg_us], (mode, k))

    def test_marker_sub_offset_shifts_the_pattern(self):
        a, b = self.tail(), self.tail()
        self.join(a, 2)
        self.join(b, 3)
        for m in (a, b):
            self.set_mode(m, 0, 63)
        a.rx_shared(ap.encode_lgt_phase(63, 7))
        b.rx_shared(ap.encode_lgt_phase(63, 7, sub=128))
        self.assertEqual(b.phase_cnt, 2042, "half of 4084 counts")
        self.assertEqual(self.net_count(a), self.net_count(b))
        d = b.mode_desc(63)
        seg_us = d["segment_10ms"] * 10000
        period = seg_us * ap.lgt_mode_segments(d["seg"])
        moved = 0
        for us in range(0, 2000000, 5000):
            pos = (7 * 4084000000 // 32768 + 4084000000 // 65536 + us) % period
            want = d["seg"][pos // seg_us]
            self.assertEqual(b.level(us)[0], want, us)
            moved += a.level(us)[0] != want
        self.assertGreater(moved, 0)

    def test_forward_delays_the_marker_without_dropping_it(self):
        m = self.tail()
        self.connect_main(m, 1)
        m.action()
        while m.sm != ap.LGT_PHASE_EVERY - 1:
            m.next_shared()
        self.set_mode(m, 0, 6)
        for _ in range(2):
            self.assertEqual(m.next_shared()[0][1], ap.PAGE_LGT_SETTINGS)
        self.assertIsNotNone(ap.decode_lgt_phase(m.next_shared()[0]))
        while m.sm % ap.LGT_PHASE_EVERY != ap.LGT_PHASE_EVERY - 1:
            m.next_shared()
        self.set_mode(m, 2, 6)
        self.assertTrue(m.next_shared()[1])
        self.assertIsNotNone(ap.decode_lgt_phase(m.next_shared()[0]))
        self.assertEqual(m.next_shared()[0][1], ap.PAGE_COMMON_REQUEST)

    class RepeatNet:
        """A main and its secondary on the shared channel, message by message."""

        def __init__(self, test, settled=True):
            self.main, self.sec = test.tail(), test.tail()
            test.connect_main(self.main, 1)
            self.main.action()
            self.sec.rx(test.CONNECT_SEC)
            self.reply, self.body = self.sec.next_shared()[0], self.main.next_shared()[0]
            # The light loses: everything, Light Settings only. The main: its answers.
            self.deaf = self.lose = self.mute = False
            self.copies = 0              # Light Settings under the light's own index
            self.run(8 if settled else 0)

        def run(self, msgs):
            for _ in range(msgs):
                body, got = self.body, None
                settings = body[1] == ap.PAGE_LGT_SETTINGS
                self.copies += settings and body[0] == 2
                if body[0] in (0, 2) and not self.deaf:
                    if body[0] == 2 and not self.mute:
                        got = self.reply
                    if not (settings and self.lose):
                        self.sec.rx_shared(body)
                    self.reply = self.sec.next_shared()[0]
                self.body = self.main.next_shared()[0]
                if got is not None:
                    self.main.rx_shared(got)

        def cmd(self, seq, mode, index=0, brake=0):
            assert self.main.rx(ap.encode_lgt_settings(index, 4, seq, mode=mode, keep_focus=True,
                                                       brake_setting=brake))

        def press(self, seq, mode=4):
            self.sec.seq, self.sec.mode = seq, mode

    def test_lost_forward_is_repeated(self):
        """As test_light_master.c's repeat cases."""
        for case in ("shown", "bounded", "pressed", "brake", "never heard"):
            with self.subTest(case=case):
                net = self.RepeatNet(self, settled=case != "never heard")
                net.lose = True
                net.cmd(10, 0 if case == "brake" else 6, brake=1)
                net.run(3)
                if case == "pressed":
                    net.press(0x61)
                    net.run(8)
                    net.copies = 0
                net.lose = case in ("bounded", "brake")
                net.run(80)
                self.assertEqual(net.copies, {"bounded": ap.LGT_REPEAT_TRIES, "pressed": 0,
                                              "brake": 0}.get(case, 1))
                self.assertEqual((net.sec.mode, net.sec.seq), {
                    "pressed": (4, 0x61), "bounded": (1, 4), "brake": (1, 4)}.get(case, (6, 10)))

    def test_press_holds_at_every_number(self):
        for gap in (False, True):
            for press in range(0x60, 0x80):
                for below in range(1, 33):
                    net, cmd = self.RepeatNet(self), press + below
                    net.cmd(cmd - (2 if below == 1 else 1), 7)
                    net.run(8)
                    net.lose = True
                    net.cmd(cmd, 6)
                    net.run(3)
                    if gap:
                        net.deaf = True
                        net.run(20)
                        self.assertIsNone(net.main.secondaries[0][1], "setup: gone")
                        net.deaf = False
                    net.press(press)
                    net.run(8)
                    net.lose, net.copies = False, 0
                    net.run(20)
                    self.assertEqual((net.copies, net.sec.mode, net.sec.seq), (0, 4, press),
                                     f"press {press:#x}, command {cmd:#x}, gap {gap}")

    def test_numbers_from_before_the_command(self):
        for settled in (False, True):
            net = self.RepeatNet(self, settled)
            net.lose = net.mute = True
            net.cmd(0x72, 6)
            net.run(8)
            net.press(0x61)              # before the main heard the light
            net.run(8)
            net.lose = net.mute = False
            net.run(60)
            self.assertEqual((net.copies, net.sec.mode), (0, 4), settled)
            # Three in quick succession; bit i of got: the light received number i.
            for got in range(8):
                net = self.RepeatNet(self, settled)
                net.mute = True
                for i, mode in enumerate((7, 1, 6)):
                    net.lose = not got >> i & 1
                    net.cmd(0x71 + i, mode)
                    net.run(3)
                net.lose = net.mute = False
                net.copies = 0
                net.run(60)
                self.assertEqual((net.copies, net.sec.mode),
                                 (0, 7) if got == 1 else (int(got < 4), 6), (settled, got))
        # A brake after the lost mode: for every light it is still owed the mode, for
        # the light alone page 1 keeps the brake's number.
        for index, want in ((0, (1, 6, 0x71)), (2, (0, 1, 0x72))):
            net = self.RepeatNet(self)
            net.lose = True
            net.cmd(0x71, 6)
            net.run(3)
            net.lose = False
            net.cmd(0x72, 0, index=index, brake=1)
            net.run(2)
            net.copies = 0
            net.run(60)
            self.assertEqual((net.copies, net.sec.mode, net.sec.seq), want)

    def test_silent_secondary_is_no_longer_relayed(self):
        main, sec = self.tail(), self.tail()
        main.rx(self.CONNECT_MAIN)
        sec.rx(self.CONNECT_SEC)
        main.next_shared()
        reply, _ = sec.next_shared()
        self.assertTrue(main.rx_shared(reply))
        polls = 0
        while polls < 1 + 2 * ap.LGT_MISSED_ROUNDS:
            body, _ = main.next_shared()
            polls += body[1] == ap.PAGE_COMMON_REQUEST
        self.assertIsNotNone(main.secondaries[0][1])
        while main.next_shared()[0][1] != ap.PAGE_COMMON_REQUEST:
            pass
        self.assertIsNone(main.secondaries[0][1])
        self.assertTrue(main.rx_shared(reply))
        self.assertIsNotNone(main.secondaries[0][1])

    def test_intensity_and_sub_light_commands(self):
        adj = self.light_settings(0, 0, 0x20, 0, 30)
        m = self.tail(intensity_capable=False, initial_mode=1)
        self.assertTrue(m.rx(adj))
        self.assertEqual(m.intensity, 100)
        m = self.tail(initial_mode=1)
        self.assertTrue(m.rx(adj))
        self.assertEqual(m.intensity, 30)
        self.assertTrue(m.rx(self.light_settings(0, 0, 0, 10, 0xFF)))
        self.assertEqual(m.intensity, 100)
        for _ in range(33):
            m.tick()
        self.assertEqual((m.mode, m.intensity), (1, 30))
        n = len(m.applied)
        self.assertTrue(m.rx(self.light_settings(0, 1, 0, 4, 0xFF)))
        self.assertEqual(len(m.applied), n)
        self.assertEqual(m.mode, 1)
        self.assertEqual(m.seq, 0x90)
        self.assertTrue(m.rx(self.light_settings(0, 1 | 8, 0, 4, 0xFF)))
        self.assertEqual(m.mode, 4)

    def test_turn_signal_cancels_itself(self):
        m = self.tail(initial_mode=1)
        self.assertTrue(m.rx(self.settings(self.OFF_ALL, 10)))
        for _ in range(32):
            m.tick()
        self.assertEqual(m.mode, 10)
        m.tick()
        self.assertEqual(m.mode, 1)
        self.assertEqual(m.applied[-1][0], 1)

    def test_main_polls_and_relays_a_secondary(self):
        main, sec = self.tail(), self.tail()
        main.rx(self.CONNECT_MAIN)
        sec.rx(self.CONNECT_SEC)
        for _ in range(2):
            body, _ = main.next_shared()
            self.assertEqual(body[:2], bytes([2, ap.PAGE_COMMON_REQUEST]))
        self.assertTrue(main.rx_shared(sec.next_shared()[0]))
        for _ in range(3):
            main.next()
        seq = [main.next() for _ in range(5)]
        self.assertEqual(seq[4][:2], bytes([1, 2]))

    def test_secondary_leaves_the_network(self):
        m = self.tail()
        m.rx(self.CONNECT_SEC)
        m.action()
        self.assertTrue(m.rx_shared(ap.lgt_to_shared(ap.encode_lgt_disconnect(0, 4))))
        self.assertEqual((m.role, m.index), (ap.LGT_UNCONNECTED, 0))
        self.assertEqual(m.action()[0], ap.LGT_ACT_CLOSE_SHARED)
        m.rx(self.CONNECT_SEC)
        m.action()
        m.shared_lost()
        self.assertEqual(m.role, ap.LGT_UNCONNECTED)
        self.assertEqual(m.action()[0], ap.LGT_ACT_CLOSE_SHARED)

    def test_every_page_decodes(self):
        m = self.tail()
        m.rx(self.CONNECT_MAIN)
        for _ in range(40):
            self.assertNotIn("raw", ap.decode(m.next(), ap.LGT_DEVICE_TYPE))

    # -- group sync, the master's side (test_light_master.c after "Group
    #    sync (radiant_light_sync.h): the master's side") --
    MSG_US_T = 124634

    def init_group(self, mode, **kw):
        m = self.tail(group_sync=True, **kw)
        if mode:
            self.set_mode(m, 0, mode)
        return m

    @staticmethod
    def next_f9(m, limit):
        """Messages until the next 0xF9 (or -1): (count, decoded, body)."""
        for i in range(1, limit + 1):
            m.tick()
            b = m.next_at(1000)
            if b[0] == ap.LGT_PAGE_GROUP:
                g = ap.decode_lgt_group(b)
                assert g is not None
                return i, g, b
        return -1, None, None

    def test_group_page_in_the_rotation(self):
        m = self.init_group(ap.LGT_MODE_BEACON)
        self.assertEqual(self.next_f9(m, 40)[0], -1, "no domain yet")
        m.group_set(4242, 3)
        n, g, b = self.next_f9(m, 8)
        self.assertGreater(n, 0)
        self.assertEqual(b[5] | (b[6] << 8), 4242)
        self.assertEqual(b[7], 3)
        self.assertFalse(g["relay"])
        self.assertEqual(g["pos"], m.cycle_pos(1000))
        self.assertEqual(self.next_f9(m, 9)[0], ap.LGT_GROUP_EVERY)
        # A page 1 event takes the slot: the 0xF9 is owed, not dropped.
        for _ in range(7):
            m.tick()
            m.next_at(1000)
        self.set_mode(m, 0, 6)
        self.assertEqual(self.next_f9(m, 9)[0], 1 + ap.LGT_EVENT_REPEATS,
                         "after the event repeats")
        # Mode 0. NOTE: the C case sends mode 0 with beam "keep", which
        # changes nothing (apply_settings sets a mode only when it is not
        # 0); beam off is what turns a light off.
        self.assertTrue(m.rx(self.settings(self.OFF_ALL, 0, beam=ap.LGT_BEAM_OFF, index=0)))
        self.assertEqual(m.mode, 0)
        self.assertEqual(m.group_role(), ap.LGT_SYNC_OFF)
        self.assertEqual(self.next_f9(m, 40)[0], -1, "mode 0: nothing to sync")
        m = self.tail()                 # built without group sync
        self.set_mode(m, 0, ap.LGT_MODE_BEACON)
        m.group_set(4242, 3)
        self.assertEqual(m.group_role(), ap.LGT_SYNC_OFF)
        self.assertEqual(self.next_f9(m, 40)[0], -1)

    def test_mode_0_with_beam_keep_changes_nothing(self):
        """What the C group-rotation case sends for "mode 0"."""
        m = self.init_group(6)
        self.set_mode(m, 0, 0)
        self.assertEqual(m.mode, 6)
        self.assertEqual(m.group_role(), ap.LGT_SYNC_LEAD)

    def test_group_cmd(self):
        m = self.init_group(ap.LGT_MODE_BEACON)
        self.assertEqual(m.group_role(), ap.LGT_SYNC_LEAD)
        b = ap.encode_lgt_group_cmd(0, 0x42, False)
        self.assertTrue(m.rx(b))
        self.assertEqual(m.group_role(), ap.LGT_SYNC_OFF)
        b = m.next()
        self.assertEqual(b[0], ap.PAGE_LGT_STATE)
        self.assertEqual(b[4], 0x42, "seq echoed")
        self.connect_main(m, 1)
        m.action()
        ph = None
        for _ in range(20):
            m.tick()
            body, _ = m.next_shared()
            ph = ap.decode_lgt_phase(body)
            if ph is not None:
                break
        self.assertTrue(ph["sync_off"], "the network leaves as one unit")
        self.assertFalse(m.rx(ap.encode_lgt_group_cmd(2, 0x43, True)), "a secondary's index")
        self.assertTrue(m.rx(ap.encode_lgt_group_cmd(1, 0x43, True)))
        self.assertEqual(m.group_role(), ap.LGT_SYNC_LEAD)
        m = self.tail()
        self.set_mode(m, 0, ap.LGT_MODE_BEACON)
        self.assertFalse(m.rx(ap.encode_lgt_group_cmd(0, 0x44, False)), "built without it")
        b = m.next()
        self.assertEqual(b[0], ap.PAGE_LGT_STATE)
        self.assertNotEqual(b[4], 0x44, "no echo: the controller reports failed")
        self.assertFalse(self.init_group(6).rx(bytes([0xFA, 0, 0x52, 1, 9, 2, 0xFF, 0xFF])),
                         "reserved flag bit: refused")

    def test_group_role_of_a_secondary(self):
        m = self.init_group(ap.LGT_MODE_BEACON)
        self.join(m, 2)
        self.assertEqual(m.group_role(), ap.LGT_SYNC_OFF, "just connected: waits for a marker")
        for _ in range(ap.LGT_FOREIGN_MSGS):
            m.tick()
        self.assertEqual(m.group_role(), ap.LGT_SYNC_LEAD, "10 s without one: a foreign main")
        self.assertTrue(m.rx_shared(ap.encode_lgt_phase(ap.LGT_MODE_BEACON, 9)))
        self.assertEqual(m.group_role(), ap.LGT_SYNC_FOLLOW)
        for _ in range(ap.LGT_FOREIGN_MSGS - 1):
            m.tick()
        self.assertEqual(m.group_role(), ap.LGT_SYNC_FOLLOW)
        m.tick()
        self.assertEqual(m.group_role(), ap.LGT_SYNC_LEAD, "10 s")
        self.assertTrue(m.rx_shared(ap.encode_lgt_phase(ap.LGT_MODE_BEACON, 9, True)))
        self.assertEqual(m.group_role(), ap.LGT_SYNC_OFF)
        # A follower's 0xF9 is marked relay.
        self.assertTrue(m.rx_shared(ap.encode_lgt_phase(ap.LGT_MODE_BEACON, 9)))
        m.group_set(4242, 3 | ap.LGT_GROUP_RELAY)
        n, g, _ = self.next_f9(m, 8)
        self.assertGreater(n, 0)
        self.assertTrue(g["relay"])

    def test_group_small_correction(self):
        """A small move back is held too (no dark segment grows) but is not
        busy: taken in the next flash. Forward is at once."""
        m = self.init_group(ap.LGT_MODE_BEACON)
        for _ in range(5):
            m.tick()
        self.assertEqual(m.level(0)[0], ap.LGT_LEVEL_OFF)
        p0 = m.cycle_pos(0)
        m.group_correct(-600)
        self.assertFalse(m.group_busy(), "small: the 0xF9 goes on")
        self.assertEqual(m.cycle_pos(0), p0, "dark: nothing moves yet")
        for _ in range(16):
            m.tick()
        self.assertEqual(m.hold_left, 0, "taken in the next flash")
        # Within the commit's rounding (down, never into the dark before).
        self.assertLessEqual(abs(ap._s16(m.cycle_pos(0) - (p0 + 16 * 4084 - 600))), 2)
        p0 = m.cycle_pos(0)
        m.group_correct(5000)
        self.assertEqual(m.cycle_pos(0), p0, "applied at the tick")
        m.tick()
        self.assertEqual((p0 + 4084 + 5000) & 0xFFFF, m.cycle_pos(0),
                         "forward: at once (never asked large by the sync module)")
        m.group_correct(-4400 - 4084 * 3)
        self.assertTrue(m.group_busy(), "large back: busy, from the call")

    def run_levels(self, m, msgs, phase_us=500):
        """(dark_max, lit_max, lit_min) in ms over `msgs` messages, sampling
        every ms of REAL time (a message is 124633.8 us), `phase_us` after
        each ms; the first run is partial and not measured.

        Differs from the C helper on purpose: that one takes 125 samples per
        message at us = 0, 1000, ... 124000, so (1) every run reads 0.3 %
        long (a 1000 ms segment reads 1003, over its own
        dark_ms + 2 bound with no hold at all), and (2) the us = 0 sample
        lands on the few-us dark blip a hold leaves at each tick
        (test_hold_leaves_no_dark_blip_at_a_tick)."""
        dark_max, lit_max, lit_min = 0, 0, 1 << 32
        started, lit, n = False, None, 0
        k, t = 0, phase_us
        end = msgs * 4084 * 1000000 // 32768
        while t < end:
            while (k + 1) * 4084 * 1000000 // 32768 <= t:
                m.tick()
                k += 1
            lv = m.level(t - k * 4084 * 1000000 // 32768)[0] != ap.LGT_LEVEL_OFF
            if lit is None:
                lit = lv
            if lv != lit:
                if started and lit:
                    lit_max, lit_min = max(lit_max, n), min(lit_min, n)
                elif started:
                    dark_max = max(dark_max, n)
                started, lit, n = True, lv, 0
            n += 1
            t += 1000
        while k < msgs:
            m.tick()
            k += 1
        return dark_max, lit_max, lit_min

    def test_group_hold_only_lengthens_flashes(self):
        """Beacon, slow flash (6) and fast flash (7), as the C case."""
        self.check_hold_only_lengthens((ap.LGT_MODE_BEACON, 6, 7))

    def check_hold_only_lengthens(self, modes):
        for mode in modes:
            with self.subTest(mode=mode):
                m = self.init_group(mode)
                d = m.mode_desc(mode)
                seg_ms = d["segment_10ms"] * 10
                segs = d["seg"][:ap.lgt_mode_segments(d["seg"])]
                dark_ms = seg_ms * sum(1 for s in segs if s == ap.LGT_LEVEL_OFF)
                lit_ms = seg_ms * sum(1 for s in segs if s != ap.LGT_LEVEL_OFF)
                for _ in range(3):
                    m.tick()
                p0 = m.cycle_pos(0)
                m.group_correct(-32000)                 # ~977 ms back
                dark_max, lit_max, lit_min = self.run_levels(m, 160)
                self.assertFalse(m.group_busy(), "absorbed")
                self.assertLessEqual(dark_max, dark_ms + 2)
                self.assertGreaterEqual(lit_min + 2, lit_ms, "a flash cut")
                self.assertLessEqual(lit_max, lit_ms + 250 + 2, "a flash held too long")
                self.assertGreater(lit_max, lit_ms + 100, "the hold showed")
                self.assertLessEqual(m.held_max, ap.LGT_HOLD_BUDGET)
                want = (p0 + 160 * 4084 - 32000) & 0xFFFF
                self.assertLessEqual(abs(ap._s16(m.cycle_pos(0) - want)), 2,
                                     "moved by the correction")

    def test_hold_leaves_no_dark_blip_at_a_tick(self):
        """While a hold sits on a lit edge, the tick's commit (rounded down,
        2 us short) leaves the position inside the flash: no dark blip at
        the tick (rounding to nearest left it up to ~7 us before)."""
        for mode in (ap.LGT_MODE_BEACON, 6, 7):
            m = self.init_group(mode)
            for _ in range(3):
                m.tick()
            m.group_correct(-32000)
            for k in range(160):
                end = m.level(124633)[0]
                m.tick()
                if end != ap.LGT_LEVEL_OFF and m.hold_left > 0:
                    self.assertNotEqual(m.level(0)[0], ap.LGT_LEVEL_OFF, (mode, k))

    def test_group_hold_in_a_steady_mode_is_immediate(self):
        m = self.init_group(1)
        p0 = m.cycle_pos(0)
        m.group_correct(-20000)
        self.assertFalse(m.group_busy())
        m.tick()
        self.assertEqual(m.cycle_pos(0), (p0 + 4084 - 20000) & 0xFFFF)
        # A hold under way when the mode turns steady: the rest at once.
        m = self.init_group(ap.LGT_MODE_BEACON)
        p0 = m.cycle_pos(0)
        m.group_correct(-20000)
        m.tick()
        self.assertTrue(m.group_busy(), "dark: still to hold")
        self.set_mode(m, 0, 1)
        m.tick()
        self.assertFalse(m.group_busy())
        self.assertEqual(m.cycle_pos(0), (p0 + 2 * 4084 - 20000) & 0xFFFF)

    def test_secondary_ahead_of_its_marker_holds(self):
        m = self.init_group(ap.LGT_MODE_BEACON)
        self.join(m, 2)
        # The Edge Connect says "steady" (byte 4 0x58): the join turned the
        # light to mode 1, which has no phase and never holds. The C case
        # misses this (its join() does the same); Beacon again here.
        self.assertEqual(m.mode, 1)
        self.set_mode(m, 0, ap.LGT_MODE_BEACON)
        self.assertTrue(m.rx_shared(ap.encode_lgt_phase(ap.LGT_MODE_BEACON, 100)))
        self.assertEqual(self.net_count(m), 100, "first marker: set")
        m.tick()
        self.assertTrue(m.rx_shared(ap.encode_lgt_phase(ap.LGT_MODE_BEACON, 100)))
        self.assertEqual(self.net_count(m), 101, "not jumped back")
        self.assertTrue(m.group_busy())
        self.assertEqual(m.hold_left, 4084)
        self.assertTrue(m.rx_shared(ap.encode_lgt_phase(ap.LGT_MODE_BEACON, 110)))
        self.assertEqual(self.net_count(m), 110, "behind: jump")
        self.assertFalse(m.group_busy())

    def test_group_light_keeps_phase_across_mode_change(self):
        m = self.init_group(ap.LGT_MODE_BEACON)
        for _ in range(37):
            m.tick()
        p = m.cycle_pos(0)
        self.set_mode(m, 0, 6)
        self.assertEqual(m.cycle_pos(0), p)

    def test_radio_silent_light_keeps_its_pattern(self):
        m = self.init_group(ap.LGT_MODE_BEACON)
        m.group_correct(-20000)
        m.tick()                                   # the hold starts
        self.assertTrue(m.group_busy())
        for s in range(0, 600, 7):
            lit = sum(m.level(s * 1000000 + ms * 1000)[0] != ap.LGT_LEVEL_OFF
                      for ms in range(1000))
            self.assertTrue(99 <= lit <= 101 + 250, (s, lit))

    def test_cycle_pos_across_the_wrap(self):
        m = self.init_group(ap.LGT_MODE_BEACON)
        m.tick_n, m.phase_origin = 65530, 0
        prev = m.cycle_pos(0)
        for _ in range(12):
            m.tick()
            self.assertEqual((m.cycle_pos(0) - prev) & 0xFFFF, 4084)
            prev = m.cycle_pos(0)

    def test_marker_rounds_phase_cnt_with_carry(self):
        m = self.tail()
        self.connect_main(m, 1)
        m.action()
        for cnt, sub, carry in ((0, 0, 0), (8, 1, 0), (2042, 128, 0), (4076, 255, 0),
                                (4077, 0, 1), (4083, 0, 1)):
            m.phase_cnt = cnt
            ph = ap.decode_lgt_phase(m._marker())
            self.assertEqual((ph["sub"], ph["net_count"]),
                             (sub, (self.net_count(m) + 1 + carry) & 0xFFFF), cnt)

    def test_group_pages_decode_for_sniffers(self):
        g = ap.encode_lgt_group(0xBEEF, 23001, 5, True)
        d = ap.decode(g, ap.LGT_DEVICE_TYPE)
        self.assertEqual((d["page"], d["pos"], d["domain"], d["age"], d["relay"]),
                         (0xF9, 0xBEEF, 23001, 5, True))
        self.assertEqual(ap.encode_lgt_page(d), g)
        c = ap.encode_lgt_group_cmd(3, 7, True)
        d = ap.decode(c, ap.LGT_DEVICE_TYPE)
        self.assertEqual((d["page"], d["index"], d["seq"], d["on"]), (0xFA, 3, 7, True))
        self.assertEqual(ap.encode_lgt_page(d), c)
        d = ap.decode(ap.lgt_to_shared(c), ap.LGT_SHARED_DEVICE_TYPE)
        self.assertEqual((d["page"], d["index"], d["shared"]), (0xFA, 3, True))
        bad = g[:5] + b"\x00\x00" + g[7:]          # domain 0: opaque, still carried
        d = ap.decode(bad, ap.LGT_DEVICE_TYPE)
        self.assertTrue(d["manufacturer_specific"])
        self.assertEqual(ap.encode_lgt_page(d), bad)

    # -- page 34 Brake Override, Auto Intensity, overrides --
    @staticmethod
    def p34(index=0, seq=0x90, **kw):
        return ap.encode_lgt_settings(index, 4, seq, **kw)

    @staticmethod
    def intensity(m):
        return ap.decode_lgt_state(m._page1())["intensity"]

    def test_brake_override_lights_a_dark_segment(self):
        m = self.tail(initial_mode=6, sync_brake=True)
        self.assertTrue(ap.decode_lgt_caps(m._page2())["sync_brake"])
        self.assertEqual(m._page2()[6] & 0x80, 0x80, "page 2 byte 6 bit 7")
        self.assertEqual((m.level(0), m.output(0)), ((0, 0), 0), "mode 6 starts dark")
        self.assertEqual(self.intensity(m), 100)
        m.event_left = 0
        self.assertTrue(m.rx(self.p34(brake_setting=1)))
        self.assertEqual(m.mode, 6, "a brake is no mode")
        self.assertEqual(m.output(0), ap.LGT_LEVEL_HIGH)
        self.assertEqual(m.level(0), (0, 0), "the pattern runs on beneath it")
        self.assertEqual(m.output(500000), ap.LGT_LEVEL_HIGH)
        self.assertEqual(m.overrides(), 1 << ap.LGT_OVR_BRAKE)
        self.assertEqual(m.event_left, ap.LGT_EVENT_REPEATS)
        self.assertEqual(ap.decode_lgt_state(m.next())["intensity"], ap.LGT_INTENSITY_BRAKE)
        self.assertEqual(m.applied[-1], (6, False, 100), "apply() keeps the percentage")
        self.assertTrue(m.rx(self.p34(brake_setting=2)))
        self.assertEqual((m.output(0), m.overrides(), self.intensity(m)), (0, 0, 100))
        # Without a cancel: 5 s, rounded up to whole messages (41).
        msgs = -(-ap.LGT_BRAKE_TIMEOUT_MS * 32768 // (ap.LGT_MSG_COUNTS * 1000))
        self.assertEqual(msgs, 41)
        m.rx(self.p34(brake_setting=1))
        for _ in range(msgs - 1):
            m.tick()
        self.assertEqual(m.overrides(), 1)
        m.event_left = 0
        m.tick()
        self.assertEqual(m.overrides(), 0, "ended at its tick")
        self.assertEqual(m.event_left, ap.LGT_EVENT_REPEATS, "page 1 repeats the end")
        self.assertEqual(self.intensity(m), 100)
        # A repeated force restarts the time.
        m.rx(self.p34(brake_setting=1))
        for _ in range(30):
            m.tick()
        m.event_left = 0
        m.rx(self.p34(brake_setting=1))
        for _ in range(msgs - 1):
            m.tick()
        self.assertEqual(m.overrides(), 1, "restarted at the second force")
        m.tick()
        self.assertEqual(m.overrides(), 0)
        # Its own timeout, rounded up: 1000 ms is 9 messages.
        m = self.tail(initial_mode=6, sync_brake=True, brake_timeout_ms=1000)
        m.rx(self.p34(brake_setting=1))
        self.assertEqual(m.ovr_left[ap.LGT_OVR_BRAKE], 9)
        with self.assertRaises(ValueError):
            self.tail(brake_timeout_ms=0x10000)

    def test_brake_and_mode_off(self):
        m = self.tail(sync_brake=True)
        before = self.intensity(m)
        self.assertTrue(m.rx(self.p34(brake_setting=1)))
        self.assertEqual((m.ovr_left, m.overrides(), m.output(0)), ([0] * 4, 0, 0),
                         "a light that is off stays dark")
        self.assertEqual(self.intensity(m), before)
        m = self.tail(initial_mode=6, sync_brake=True)
        m.rx(self.p34(brake_setting=1))
        self.assertTrue(m.rx(self.settings(self.OFF_ALL, 0, beam=ap.LGT_BEAM_OFF, index=0)))
        self.assertEqual((m.mode, m.output(0), m.overrides()), (0, 0, 0))
        self.assertEqual(m.ovr_left[ap.LGT_OVR_BRAKE], 0, "cleared by the mode 0")
        self.assertTrue(m.rx(self.settings(self.OFF_ALL, 6, index=0)))
        self.assertEqual((m.overrides(), m.output(0)), (0, 0), "not back with mode 6")
        self.assertEqual(self.intensity(m), 100)
        # Brake and its timeout in the same message as the mode 0: dark.
        m.rx(self.p34(brake_setting=1, beam=ap.LGT_BEAM_OFF))
        self.assertEqual((m.mode, m.overrides()), (0, 0))

    def test_brake_ignored_without_sync_brake(self):
        m = self.tail(initial_mode=6)
        caps = ap.decode_lgt_caps(m._page2())
        self.assertFalse(caps["sync_brake"] or caps["auto_intensity"])
        self.assertEqual(m._page2()[6] & 0x80, 0)
        self.assertTrue(m.rx(self.p34(brake_setting=1)), "the command is still taken")
        self.assertEqual((m.overrides(), m.output(0), self.intensity(m)), (0, 0, 100))
        self.assertEqual(m.seq, 0x90, "and echoed")

    def test_auto_intensity(self):
        m = self.tail(initial_mode=1, auto_intensity=True)
        caps = ap.decode_lgt_caps(m._page2())
        self.assertTrue(caps["auto_intensity"])
        self.assertEqual(m._page2()[2] & 1, 1, "light properties bit 0")
        self.assertTrue(m.rx(self.p34(auto_setting=2)))
        self.assertTrue(m.auto_on)
        self.assertEqual(self.intensity(m), ap.LGT_INTENSITY_AUTO)
        self.assertEqual(m.applied[-1], (1, False, ap.LGT_INTENSITY_AUTO))
        self.assertTrue(m.rx(self.p34(auto_setting=0)))
        self.assertTrue(m.auto_on, "0 leaves it")
        reserved = bytearray(self.p34())
        reserved[5] |= 3
        self.assertTrue(m.rx(bytes(reserved)))
        self.assertEqual(self.intensity(m), ap.LGT_INTENSITY_AUTO, "3 (reserved) leaves it")
        self.assertTrue(m.rx(self.p34(auto_setting=1)))
        self.assertEqual((self.intensity(m), m.applied[-1]), (100, (1, False, 100)))
        m.rx(self.p34(auto_setting=2))
        self.assertTrue(m.rx(self.p34(adjust_intensity=True, adjustment=40)))
        self.assertFalse(m.auto_on, "a rider's level ends auto")
        self.assertEqual((self.intensity(m), m.applied[-1][2]), (40, 40))
        m.rx(self.p34(auto_setting=2, adjust_intensity=True, adjustment=50))
        self.assertTrue(m.auto_on, "unless the same command turns auto on")
        self.assertEqual((m.intensity, self.intensity(m)), (50, ap.LGT_INTENSITY_AUTO))
        # Brake before auto (7.4.9); mode 0 shows neither.
        m = self.tail(initial_mode=1, auto_intensity=True, sync_brake=True)
        m.rx(self.p34(auto_setting=2, brake_setting=1))
        self.assertEqual(self.intensity(m), ap.LGT_INTENSITY_BRAKE)
        m.rx(self.p34(brake_setting=2))
        self.assertEqual(self.intensity(m), ap.LGT_INTENSITY_AUTO)
        m.rx(self.settings(self.OFF_ALL, 0, beam=ap.LGT_BEAM_OFF, index=0))
        self.assertEqual(self.intensity(m), 0)
        self.assertEqual(m.applied[-1], (0, False, 0))
        # Without cfg auto_intensity: ignored.
        m = self.tail(initial_mode=1)
        m.rx(self.p34(auto_setting=2))
        self.assertFalse(m.auto_on)
        self.assertEqual((self.intensity(m), m.applied[-1][2]), (100, 100))

    def test_generic_override(self):
        m = self.tail(initial_mode=6)
        m.event_left = 0
        m.override(ap.LGT_OVR_MAKER, ap.LGT_LEVEL_MED, 1000)
        self.assertEqual(m.event_left, 0, "page 1 shows only a brake")
        self.assertEqual(self.intensity(m), 100)
        self.assertEqual((m.level(0)[0], m.output(0)), (0, ap.LGT_LEVEL_MED))
        self.assertEqual(m.output(500000), ap.LGT_LEVEL_HIGH, "the brighter of the two")
        self.assertEqual(m.overrides(), 1 << ap.LGT_OVR_MAKER)
        for _ in range(8):                       # 1000 ms: 9 messages
            m.tick()
        self.assertEqual(m.overrides(), 1 << ap.LGT_OVR_MAKER)
        m.tick()
        self.assertEqual(m.overrides(), 0)
        for bad in ((ap.LGT_OVERRIDES, 1, 100), (0, ap.LGT_LEVEL_HIGH + 1, 100),
                    (-1, 1, 100), (0, 1, 0x10000)):
            with self.assertRaises(ValueError, msg=bad):
                m.override(*bad)
        m.override(3, ap.LGT_LEVEL_LOW, ap.LGT_OVR_UNTIL_CLEARED)
        m.override(ap.LGT_OVR_BRAKE_LOCAL, ap.LGT_LEVEL_HIGH, 2000)
        self.assertEqual(m.overrides(), 0b1010)
        self.assertEqual(self.intensity(m), ap.LGT_INTENSITY_BRAKE, "the local brake")
        self.assertEqual(m.event_left, ap.LGT_EVENT_REPEATS)
        for _ in range(1000):
            m.tick()
        self.assertEqual(m.overrides(), 0b1000, "held until cleared")
        m.override(3, ap.LGT_LEVEL_OFF, 100)
        self.assertEqual(m.overrides(), 0)
        m.override(3, ap.LGT_LEVEL_LOW, 100)
        m.override(3, ap.LGT_LEVEL_LOW, 0)
        self.assertEqual(m.overrides(), 0, "ms 0 clears")
        # Mode 0 stays dark; a maker's source outlives it, the brakes do not.
        m.override(2, ap.LGT_LEVEL_HIGH, ap.LGT_OVR_UNTIL_CLEARED)
        m.override(ap.LGT_OVR_BRAKE_LOCAL, ap.LGT_LEVEL_HIGH, ap.LGT_OVR_UNTIL_CLEARED)
        m.rx(self.settings(self.OFF_ALL, 0, beam=ap.LGT_BEAM_OFF, index=0))
        self.assertEqual((m.output(0), m.output(500000), m.overrides()), (0, 0, 0))
        m.override(3, ap.LGT_LEVEL_HIGH, 500)
        self.assertEqual((m.output(0), m.overrides()), (0, 0))
        m.rx(self.settings(self.OFF_ALL, 6, index=0))
        self.assertEqual(m.overrides(), 0b1100)
        self.assertEqual(m.output(0), ap.LGT_LEVEL_HIGH)
        self.assertNotEqual(self.intensity(m), ap.LGT_INTENSITY_BRAKE)
        # A steady mode: the override only when brighter.
        m = self.tail(initial_mode=4)            # steady LOW
        m.override(2, ap.LGT_LEVEL_MED, 100)
        self.assertEqual((m.level(0)[0], m.output(0)), (ap.LGT_LEVEL_LOW, ap.LGT_LEVEL_MED))
        m = self.tail(initial_mode=1)            # steady HIGH
        m.override(2, ap.LGT_LEVEL_LOW, 100)
        self.assertEqual(m.output(0), ap.LGT_LEVEL_HIGH)

    def test_brake_only_mode_and_truly_off(self):
        """Owner ruling 78: mode 61 is dark except for a brake; mode 0 is
        dark whatever comes."""
        def dark(m):
            return not any(m.output(us) for us in range(0, 2000000, 50000))
        m = self.tail(sync_brake=True, auto_intensity=True, brake_only_mode=True)
        only = ap.LGT_MODE_BRAKE_ONLY
        self.assertTrue(m.rx(self.settings(self.OFF_ALL, only, index=0)))
        self.assertEqual(ap.decode_lgt_state(m._page1())["mode"], only)
        self.assertEqual((self.intensity(m), dark(m)), (0, True))
        self.assertTrue(m.rx(ap.encode_lgt_settings(0, 0, 5, brake_setting=1)))
        self.assertEqual((m.mode, m.output(0)), (only, ap.LGT_LEVEL_HIGH))
        self.assertEqual(self.intensity(m), ap.LGT_INTENSITY_BRAKE)
        self.assertTrue(m.rx(ap.encode_lgt_settings(0, 0, 6, brake_setting=2)))
        self.assertEqual((self.intensity(m), dark(m)), (0, True))
        self.assertTrue(m.rx(ap.encode_lgt_settings(0, 0, 7, auto_setting=2)))
        self.assertTrue(m.rx(ap.encode_lgt_settings(0, 0, 8, adjust_intensity=True,
                                                    adjustment=60)))
        self.assertEqual((self.intensity(m), dark(m)), (0, True))
        m.override(ap.LGT_OVR_BRAKE_LOCAL, ap.LGT_LEVEL_HIGH, 1000)
        self.assertEqual(m.output(0), ap.LGT_LEVEL_HIGH)
        # A head unit's plain off.
        self.assertTrue(m.rx(self.settings(self.OFF_ALL, 0, beam=ap.LGT_BEAM_OFF, index=0)))
        self.assertTrue(m.rx(ap.encode_lgt_settings(0, 0, 9, brake_setting=1)))
        m.override(ap.LGT_OVR_BRAKE_LOCAL, ap.LGT_LEVEL_HIGH, 1000)
        self.assertEqual((m.mode, m.overrides(), self.intensity(m), dark(m)), (0, 0, 0, True))

    def test_brake_only_mode_described(self):
        m = self.tail()
        self.assertFalse(m.rx(self.settings(self.OFF_ALL, 61, index=0)), "not offered")
        n = m.n_modes()
        m = self.tail(brake_only_mode=True, custom=[dict(pattern=ap.LGT_PATTERN_STEADY)])
        self.assertEqual(m.n_modes(), n + 2)
        self.assertEqual(m._mode_page(61), bytes([5, 0, 61, 0, 0, 0, 0, 0]))
        self.assertIsNotNone(m.mode_desc(60), "the maker's own start below it")
        self.assertTrue(m.rx(self.settings(self.OFF_ALL, 60, index=0)))
        self.assertEqual(m.output(0), ap.LGT_LEVEL_HIGH)
        # Without the Beacon pair it is still 61, and 62/63 are not offered.
        m = self.tail(brake_only_mode=True, beacon_modes=False)
        self.assertEqual(m.n_modes(), n - 1)
        self.assertIsNotNone(m.mode_desc(61))
        self.assertIsNone(m.mode_desc(62))
        self.assertIsNone(m.mode_desc(63))
        self.assertTrue(m.rx(self.settings(self.OFF_ALL, 61, index=0)))

    def test_main_forwards_a_brake_to_its_secondaries(self):
        m = self.tail(initial_mode=6, sync_brake=True)
        self.connect_main(m, 1)
        m.action()
        body = self.p34(0, brake_setting=1, auto_setting=2)
        self.assertTrue(m.rx(body))
        self.assertEqual(m.overrides(), 1, "the main light brakes too")
        for _ in range(2):
            fwd, acked = m.next_shared()
            self.assertFalse(acked)
            self.assertEqual(ap.lgt_from_shared(fwd), body)
            self.assertEqual(fwd[5], body[5], "byte 5 (auto, brake) carried")
        body = self.p34(2, brake_setting=2)
        self.assertTrue(m.rx(body))
        fwd, acked = m.next_shared()
        self.assertTrue(acked)
        self.assertEqual(ap.lgt_from_shared(fwd), body)
        self.assertEqual(m.overrides(), 1, "light 2's cancel is not the main's")

    def test_index_0_is_never_a_secondary(self):
        m = self.tail()
        self.connect_main(m, 2)
        m.action()
        self.assertTrue(m.rx(ap.encode_lgt_disconnect(2, 4)))
        self.assertEqual(m.secondaries[0][0], 0, "slot free")
        page1 = ap.encode_lgt_state(0, 2, 2, 1)
        self.assertFalse(m.rx_shared(ap.lgt_to_shared(page1)))
        self.assertIsNone(m.secondaries[0][1])


class TestLightSync(unittest.TestCase):
    """ap.LightSync and the 0xF9/0xFA codecs, the mirror of
    radiant_light_sync.c: the same cases as radiant/tests/src/test_light_sync.c."""

    LEAD, FOLLOW, OFF = ap.LGT_SYNC_LEAD, ap.LGT_SYNC_FOLLOW, ap.LGT_SYNC_OFF
    MIN_MS = 60000

    def setUp(self):
        """Self 100, founder of its own domain, at t = 1 s."""
        self.now = 1000
        self.s = ap.LightSync(100, self.now)

    def open_window(self, role=ap.LGT_SYNC_LEAD):
        for _ in range(100000):
            if self.s.step(self.now, role, 0, False):
                return
            self.now += 50
        self.fail("no window opened")

    def close_window(self, role=ap.LGT_SYNC_LEAD, main_dev=0, busy=False):
        self.now += ap.LGT_SYNC_WINDOW_MS
        self.assertFalse(self.s.step(self.now, role, main_dev, busy), "window closes")

    def hear(self, dev, domain, age, relay, off):
        self.s.heard(dev, {"pos": 0, "domain": domain, "age": age, "relay": relay}, off)

    def take(self):
        c = self.s.take()
        return 0 if c is None else c

    # -- codecs --
    def test_group_codec(self):
        b = ap.encode_lgt_group(0xBEEF, 23001, 5, True)
        self.assertEqual(b, bytes([0xF9, 0x52, 0x01, 0xEF, 0xBE, 0xD9, 0x59, 0x85]))
        self.assertEqual(ap.decode_lgt_group(b), {"page": 0xF9, "pos": 0xBEEF,
                                                  "domain": 23001, "age": 5, "relay": True})
        with self.assertRaises(ValueError, msg="domain 0"):
            ap.encode_lgt_group(0xBEEF, 0, 5)
        with self.assertRaises(ValueError, msg="age"):
            ap.encode_lgt_group(0xBEEF, 1, ap.LGT_SYNC_AGE_MAX + 1)
        b = bytearray(ap.encode_lgt_group(0, 1, 0))
        b[2] = 2
        self.assertIsNone(ap.decode_lgt_group(b), "version")
        b[2], b[1] = 1, 0x53
        self.assertIsNone(ap.decode_lgt_group(b), "signature")
        b[1], b[7] = 0x52, 0x80 | (ap.LGT_SYNC_AGE_MAX + 1)
        self.assertIsNone(ap.decode_lgt_group(b), "age 73 with relay")
        b[7] = 0x80 | ap.LGT_SYNC_AGE_MAX
        g = ap.decode_lgt_group(b)
        self.assertIsNotNone(g, "age 72 with relay")
        self.assertTrue(g["relay"] and g["age"] == ap.LGT_SYNC_AGE_MAX)

    def test_cmd_codec(self):
        b = ap.encode_lgt_group_cmd(0, 7, False)
        self.assertEqual(b, bytes([0xFA, 0x00, 0x52, 0x01, 0x07, 0x00, 0xFF, 0xFF]))
        b = bytearray(ap.encode_lgt_group_cmd(3, 7, True))
        self.assertEqual(ap.decode_lgt_group_cmd(b),
                         {"page": 0xFA, "index": 3, "seq": 7, "on": True})
        b[5] = 0x03
        self.assertIsNone(ap.decode_lgt_group_cmd(b), "reserved flag bit")
        b[5], b[1] = 0x01, 64
        self.assertIsNone(ap.decode_lgt_group_cmd(b), "index")
        with self.assertRaises(ValueError):
            ap.encode_lgt_group_cmd(64, 7, True)

    def test_decoders_fuzz(self):
        """Any 8 bytes decode to a value that encodes back to them, or are
        refused (the C case's generator and steering), and the sniffer path
        re-encodes every 0xF9/0xFA frame byte for byte."""
        x = 0x12345678
        ok_g = ok_c = 0
        for i in range(40000):
            b = bytearray(8)
            for k in range(8):
                x = (x * 1664525 + 1013904223) & 0xFFFFFFFF
                b[k] = x >> 24
            if i & 1:
                b[0] = 0xF9 if i & 2 else 0xFA
                b[1 if i & 2 else 2] = 0x52
                b[2 if i & 2 else 3] = 0x01
                if not i & 2 and i & 4:
                    b[1] &= 0x3F
                    b[5] &= 0x01
            g = ap.decode_lgt_group(b)
            if g is not None:
                ok_g += 1
                self.assertTrue(g["domain"] != 0 and g["age"] <= ap.LGT_SYNC_AGE_MAX)
                self.assertEqual(ap.encode_lgt_group(g["pos"], g["domain"], g["age"],
                                                     g["relay"]), bytes(b))
            c = ap.decode_lgt_group_cmd(b)
            if c is not None:
                ok_c += 1
                self.assertLessEqual(c["index"], 63)
                self.assertEqual(ap.encode_lgt_group_cmd(c["index"], c["seq"], c["on"])[:6],
                                 bytes(b[:6]), "bytes 6-7 are reserved")
            if b[0] == 0xF9 or (b[0] == 0xFA and c is None):
                d = ap.decode(bytes(b), ap.LGT_DEVICE_TYPE)
                self.assertEqual(ap.encode_lgt_page(d), bytes(b))
        self.assertTrue(ok_g > 100 and ok_c > 100, "the fuzz reached the decoders")

    def test_age_code(self):
        M = self.MIN_MS
        for ms, code in ((0, 0), (M - 1, 0), (M, 1), (2 * M - 1, 8), (2 * M, 9),
                         (3 * M + 59000, 16), (4 * M, 17), (255 * M, 64), (256 * M, 65),
                         (480 * M, 72), (0xFFFFFFFF, ap.LGT_SYNC_AGE_MAX)):
            self.assertEqual(ap.lgt_sync_age_code(ms), code, ms)
        # The floor is the exact inverse: the first ms of each code.
        self.assertEqual(ap.lgt_sync_age_floor_ms(0), 0)
        for c in range(1, ap.LGT_SYNC_AGE_MAX + 1):
            f = ap.lgt_sync_age_floor_ms(c)
            self.assertEqual(ap.lgt_sync_age_code(f), c, c)
            self.assertEqual(ap.lgt_sync_age_code(f - 1), c - 1, c)

    # -- schedule --
    def test_schedule_burst_then_fixed(self):
        opens, was = [], False
        t = self.now
        while t < self.now + 120000 and len(opens) < 8:
            op = self.s.step(t, self.LEAD, 0, False)
            if op and not was:
                opens.append(t - self.now)
            if not op and was:
                self.assertLessEqual(abs(t - self.now - opens[-1] - ap.LGT_SYNC_WINDOW_MS),
                                     10, "window length")
            was = op
            t += 10
        self.assertEqual(opens[0], 0, "a scan at switch-on")
        self.assertEqual(opens[1], 5000, "5 s for the first minute")
        self.assertEqual(opens[7], 35000)
        self.now += 60000
        self.open_window()
        a = self.now
        self.close_window()
        self.open_window()
        self.assertEqual(self.now - a, ap.LGT_SYNC_PERIOD_MS)

    def test_off_role_scans_nothing_and_restarts_burst(self):
        self.now += 200000
        for _ in range(1000):
            self.assertFalse(self.s.step(self.now, self.OFF, 0, False))
            self.now += 100
        self.assertIsNone(self.s.advert(), "no 0xF9 while off")
        self.assertTrue(self.s.step(self.now, self.LEAD, 0, False), "back on: scans at once")
        self.close_window()
        self.open_window()
        self.assertEqual(self.s.advert()[0], 100)

    # -- in-domain --
    def test_small_offset_moves_half_the_median(self):
        self.open_window()
        self.hear(200, 100, 0, False, 100)
        self.hear(300, 100, 0, False, 120)
        self.hear(400, 100, 0, False, 30000)       # a liar: the median ignores it
        self.close_window()
        self.assertEqual(self.take(), -60, "half of the median 120")
        self.assertEqual(self.take(), 0, "consumed")
        self.assertEqual(self.s.stats["last_members"], 3)

    def test_two_members_take_the_mean(self):
        self.open_window()
        self.hear(200, 100, 0, False, -100)
        self.hear(300, 100, 0, False, -300)
        self.close_window()
        self.assertEqual(self.take(), 100)

    def test_median_unwraps_around_one_second(self):
        """Offsets either side of +-1 s are neighbours (~1 ms apart), not 2 s:
        the median lies near +-1 s, never ~0 (half a cycle out); the result
        is wrapped back to int16. As the C: unwrapped around the first, then
        centred into one turn, so the order heard does not matter."""
        med = ap.LightSync._median
        self.assertEqual(med([32740, -32760]), -32760)
        self.assertEqual(med([-32760, 32740]), -32760, "either order")
        self.assertEqual(med([-32740, 32760]), 32760)
        self.assertEqual(med([32760, -32740]), 32760, "either order")
        for v in ([-32760, -32755, 32740], [32740, -32760, -32755],
                  [-32755, 32740, -32760]):
            self.assertEqual(med(v), -32760, v)
        self.assertEqual(med([100, 120, 30000]), 120, "away from +-1 s: as before")
        self.assertEqual(med([-100, -300]), -200)
        self.assertEqual(med([32767]), 32767)

    def test_median_across_the_half_cycle(self):
        """As test_light_sync.c: two members either side of +-1 s are 20
        counts apart, not 2 s (taken as numbers they averaged to ~0); as a
        pair, the one ahead moves, seen from either side."""
        for offs, want in (((32740, -32760), 0), ((-32740, 32760), -32760),
                           ((32760, 32755, -32740), -32760)):
            self.s = ap.LightSync(100, self.now)
            self.open_window()
            for k, off in enumerate(offs):
                self.hear(200 + 100 * k, 100, 0, False, off)
            self.close_window()
            self.assertEqual(self.take(), want, offs)

    def test_members_straddling_one_second(self):
        """The same pair in either order gives the same median: the
        unwrapped pair is centred into one turn before the farther-out middle
        is taken, so the order heard does not decide whether it moves."""
        self.open_window()
        self.hear(200, 100, 0, False, 32740)
        self.hear(300, 100, 0, False, -32760)
        self.close_window()
        self.assertEqual(self.s.stats["last_median"], -32760)
        self.assertEqual((self.take(), self.s.stats["large"]), (0, 0),
                         "behind by ~1 s: only one ahead moves")
        self.s = ap.LightSync(100, self.now)
        self.open_window()
        self.hear(200, 100, 0, False, -32760)
        self.hear(300, 100, 0, False, 32740)
        self.close_window()
        self.assertEqual(self.s.stats["last_median"], -32760)
        self.assertEqual((self.take(), self.s.stats["large"]), (0, 0),
                         "the same pair heard the other way round: still behind")
        self.s = ap.LightSync(100, self.now)
        self.open_window()
        for dev, off in ((200, -32760), (300, -32755), (400, 32740)):
            self.hear(dev, 100, 0, False, off)
        self.close_window()
        self.assertEqual(self.s.stats["last_median"], -32760)

    def test_two_far_apart_middles_move_once(self):
        """A rejoining subgroup: one member in step, one 370 ms behind. The
        light ahead moves once, all the way."""
        self.open_window()
        self.hear(200, 100, 0, False, 0)
        self.hear(300, 100, 0, False, 12000)
        self.close_window()
        self.assertEqual(self.take(), -12000)
        self.assertEqual(self.s.stats["large"], 1)

    def test_rate_tracks_a_50_ppm_drift(self):
        self.run_rate(ap.LGT_SYNC_AGE_MAX)

    def test_a_domain_not_worth_switching_to_keeps_the_rate(self):
        """Same run, then a domain of about the same age (code 26; own ~27 at
        ~10 min) and a higher ID: no switch, the rate stays."""
        with self.assertRaises(AssertionError):
            self.run_rate(26)
        self.assertEqual(self.s.domain, 100)
        self.assertNotEqual(self.s.rate, 0)

    def run_rate(self, switch_age):
        d = 1638                                   # counts per 1000 s: 50 ppm
        err = 0                                    # own - member, counts x 1e6
        worst = 0
        last = self.now
        for w in range(40):
            self.open_window()
            err += d * ap._u32(self.now - last)
            last = self.now
            self.hear(200, 100, 0, False, ap._s16(ap._cdiv(err, 1000000)))
            self.close_window()
            err += d * ap._u32(self.now - last)
            last = self.now
            if w >= 20:
                worst = max(worst, ap._cdiv(abs(err), 1000000))
            c = self.s.take()
            if c is not None:
                err += c * 1000000
            c = self.s.take_drift()
            if c is not None:
                err += c * 1000000
        # The leak leaves a third of it, one-sided (the member does not move).
        self.assertTrue(-1800 <= self.s.rate <= -900, self.s.rate)
        self.assertLessEqual(worst, 33)
        # A switch drops it: the rate was against the old domain (13 min
        # old by now: a far older one).
        for _ in range(2):
            self.open_window()
            self.hear(500, 500, switch_age, False, 100)
            self.close_window()
        self.assertEqual(self.s.domain, 500)
        self.assertEqual(self.s.rate, 0)

    def test_half_rounds_toward_zero_as_in_c(self):
        self.open_window()
        self.hear(200, 100, 0, False, -3)
        self.close_window()
        self.assertEqual(self.take(), 1, "-(-3)/2 = 1 in C")
        self.open_window()
        self.hear(200, 100, 0, False, -101)
        self.hear(300, 100, 0, False, -100)
        self.close_window()
        self.assertEqual(self.take(), 50, "median (-201)/2 = -100, then 100/2")

    def test_relays_count_only_without_members(self):
        self.open_window()
        self.hear(200, 100, 0, True, 0)
        self.hear(201, 100, 0, True, 0)
        self.hear(300, 100, 0, False, 400)
        self.close_window()
        self.assertEqual(self.take(), -200, "the member, not the relays")
        self.open_window()
        self.hear(200, 100, 0, True, 300)
        self.close_window()
        self.assertEqual(self.take(), -150, "a relay alone still carries the phase")

    def test_large_offset_only_ahead_moves(self):
        self.open_window()
        self.hear(200, 100, 0, False, 5000)
        self.close_window()
        self.assertEqual(self.take(), -5000, "ahead: the whole offset, by holding")
        self.assertEqual(self.s.stats["large"], 1)
        self.open_window()
        self.hear(200, 100, 0, False, -5000)
        self.close_window()
        self.assertEqual(self.take(), 0, "behind: the other light moves")
        self.open_window()
        self.hear(200, 100, 0, False, -32768)
        self.close_window()
        self.assertEqual(self.take(), 0)

    def test_busy_skips_corrections(self):
        self.open_window()
        self.hear(200, 100, 0, False, 100)
        self.close_window(busy=True)
        self.assertEqual(self.take(), 0, "still absorbing the last one")
        self.assertIsNone(self.s.advert(), "no 0xF9 mid-hold")
        self.open_window()
        self.hear(300, 50, ap.LGT_SYNC_AGE_MAX, False, 1000)   # an older domain: not taken
        self.close_window(busy=True)
        self.open_window()
        self.hear(300, 50, ap.LGT_SYNC_AGE_MAX, False, 1000)
        self.hear(200, 100, 0, False, 100)
        self.close_window(busy=True)
        self.assertEqual(self.s.stats["switches"], 0, "no switch mid-hold")
        self.assertEqual(self.s.last_member_ms, self.now, "a member still keeps the lease")

    def test_members_table_is_bounded(self):
        self.open_window()
        for i in range(40):
            self.hear(1000 + i, 100, 0, False, 40 if i < 16 else -600)
        self.hear(1000, 100, 0, False, 40)
        self.assertEqual(self.s.n_heard, ap.LGT_SYNC_MEMBERS)
        self.close_window()
        self.assertEqual(self.take(), -20, "senders past 16 ignored")

    def test_heard_outside_a_window_or_from_itself_is_ignored(self):
        self.open_window()
        self.close_window()
        self.hear(200, 100, 0, False, 100)
        self.open_window()
        self.hear(100, 100, 0, False, 100)
        self.close_window()
        self.assertEqual(self.take(), 0)

    # -- election --
    def test_older_domain_adopted_after_two_consistent_windows(self):
        self.open_window()
        self.hear(500, 500, 4, False, 2000)
        self.close_window()
        self.assertEqual(self.take(), 0, "one window: an oncoming rider changes nothing")
        self.assertEqual(self.s.domain, 100)
        self.open_window()
        self.hear(500, 500, 4, False, 2100)
        self.close_window()
        self.assertEqual(self.s.domain, 500, "joined")
        self.assertEqual(self.take(), -2100, "the newcomer moves, back, by holding")
        self.assertEqual(self.s.advert(), (500, 4), "takes the domain's age")
        self.assertEqual(self.s.stats["switches"], 1)

    def test_behind_newcomer_moves_back_the_rest_of_the_cycle(self):
        for _ in range(2):
            self.open_window()
            self.hear(500, 500, 4, False, -3000)
            self.close_window()
        self.assertEqual(self.take(), -(65536 - 3000), "never shortened: lengthened round")
        self.setUp()
        for _ in range(2):
            self.open_window()
            self.hear(500, 500, 4, False, -300)
            self.close_window()
        self.assertEqual(self.take(), 300, "within 20 ms: at once, either way")

    def test_inconsistent_or_gapped_domain_is_not_adopted(self):
        self.open_window()
        self.hear(500, 500, 4, False, 2000)
        self.close_window()
        self.open_window()
        self.hear(500, 500, 4, False, 2400)        # 12 ms jump: a spoofer
        self.close_window()
        self.assertEqual(self.s.domain, 100)
        self.open_window()
        self.close_window()
        self.open_window()
        self.hear(500, 500, 4, False, 2400)
        self.close_window()
        self.assertEqual(self.s.domain, 100)
        self.open_window()
        self.hear(500, 500, 4, False, 2400)
        self.close_window()
        self.assertEqual(self.s.domain, 500)

    def test_a_jumping_best_does_not_block_a_steady_one(self):
        """A spoofer minting ever-better domains does not block a steady
        better domain heard behind it."""
        self.open_window()
        self.hear(0xBAD, 7, 9, False, 1234)
        self.hear(500, 500, 2, False, 2000)
        self.close_window()
        self.assertEqual(len(self.s.cand), 2)
        self.assertEqual(self.s.cand[0][0], 7, "best first")
        self.open_window()
        self.hear(0xBAD, 8, 9, False, -3000)       # a new domain each time
        self.hear(500, 500, 2, False, 2000 + 20)
        self.close_window()
        self.assertEqual(self.s.domain, 500, "the steady one, in two windows")
        self.assertEqual(self.s.stats["switches"], 1)

    def test_candidates_are_bounded_best_first(self):
        self.open_window()
        for i in range(6):
            self.hear(300 + i, 10 + i, 5, False, 100 * i)
        self.close_window()
        self.assertEqual([c[0] for c in self.s.cand], [10, 11, 12, 13])

    def test_younger_domain_is_not_adopted_and_ties_go_to_lower_id(self):
        # Age our domain to code 25 (8 min) through a member.
        self.open_window()
        self.hear(200, 100, 25, False, 0)
        self.close_window()
        for _ in range(3):
            self.open_window()
            self.hear(200, 100, 25, False, 0)
            self.hear(500, 50, 17, False, 1000)    # half the age, lower ID
            self.hear(400, 40, 0, False, 2000)     # new, lower ID
            self.close_window()
        self.assertEqual(self.s.domain, 100, "the group does not jump to a newcomer")
        for _ in range(2):
            self.open_window()
            self.hear(200, 100, 25, False, 0)
            self.hear(600, 99, 18, False, 1000)    # a bit younger, lower ID
            self.close_window()
        self.assertEqual(self.s.domain, 99, "within a factor of 2 the ID decides")
        for _ in range(3):
            self.open_window()
            self.hear(700, 101, 25, False, 0)      # older, higher ID
            self.close_window()
        self.assertEqual(self.s.domain, 99)

    def test_ages_within_an_octave_do_not_swap(self):
        for _ in range(2):
            self.open_window()
            self.hear(200, 150, 25, False, 0)      # joined: ours, code 25
            self.close_window()
        self.assertEqual(self.s.domain, 150)
        for _ in range(2):
            self.open_window()
            self.hear(200, 150, 25, False, 0)
            self.hear(50, 50, 24, False, 900)      # one code younger, lower ID
            self.close_window()
        self.assertEqual(self.s.domain, 50)
        for _ in range(4):
            self.open_window()
            self.hear(50, 50, 24, False, 0)
            self.hear(200, 150, 31, False, 900)    # the old domain rolled over first
            self.close_window()
        self.assertEqual(self.s.domain, 50, "7 codes older: no swap back")
        self.assertEqual(self.s.stats["flip_backs"], 0)
        # An established domain still takes a light that is new.
        self.setUp()
        for _ in range(2):
            self.open_window()
            self.hear(300, 300, 1, False, 0)
            self.close_window()
        self.assertEqual(self.s.domain, 300)

    def test_restarted_founder_joins_its_old_group(self):
        # The founder, just restarted: its own ID heard at an established age.
        for _ in range(2):
            self.open_window()
            self.hear(200, 100, 25, False, -5000)
            self.hear(300, 100, 25, False, -5000)
            self.close_window()
        self.assertEqual(self.s.stats["switches"], 1, "joined as a newcomer")
        self.assertEqual(self.s.stats["large"], 0)
        self.assertEqual(self.take(), -ap.LGT_SYNC_CYCLE + 5000, "it moves, back")
        self.assertEqual(self.s.advert(), (100, 25), "the old group's age, not 0")
        # A member of that group: the founder heard at age 0 is not a member.
        self.setUp()
        for _ in range(2):
            self.open_window()
            self.hear(50, 50, 25, False, 0)
            self.close_window()
        self.assertEqual(self.s.domain, 50)
        self.take()
        for _ in range(3):
            self.open_window()
            self.hear(50, 50, 0, False, -5000)     # restarted, behind us
            self.hear(60, 50, 25, False, 0)
            self.close_window()
            self.assertEqual(self.take(), 0, "the group stays")
        self.assertEqual(self.s.domain, 50)
        self.assertEqual(self.s.stats["large"], 0)
        self.assertEqual(self.s.stats["switches"], 1)

    def windows(self, dev, domain, code, n=2):
        for _ in range(n):
            self.open_window()
            self.hear(dev, domain, code, False, 0)
            self.close_window()

    def test_three_domains_do_not_cycle(self):
        """B -> A by ID, A -> C by age, C -> B by ID would close a cycle: a
        step by age must be an octave above the oldest domain held in the
        last 10 min (B, 27), not above the one held now (A, 20)."""
        for dev, domain, code in ((220, 20, 27), (210, 10, 20), (230, 30, 34),
                                  (220, 20, 27), (230, 30, 34)):
            self.windows(dev, domain, code)
        self.assertEqual(self.s.domain, 10, "C is not an octave above B")
        self.assertEqual(self.s.stats["switches"], 2)
        self.assertEqual(self.s.stats["flip_backs"], 0)
        self.windows(230, 30, 35)
        self.assertEqual(self.s.domain, 30, "an octave above B: taken")
        # A heard throughout (the light never left the area of A).
        self.setUp()
        for dev, domain, code in ((230, 30, 34), (220, 20, 27), (230, 30, 34)):
            for _ in range(2):
                self.open_window()
                self.hear(210, 10, 20, False, 0)
                self.hear(dev, domain, code, False, 0)
                self.close_window()
        self.assertEqual(self.s.domain, 10)
        self.assertEqual(self.s.stats["flip_backs"], 0)

    def test_steps_down_by_id_do_not_climb_back(self):
        """Steps down by ID (each under an octave, together over one) then a
        step up by age to where it started: not taken."""
        for domain, code in ((340, 46), (299, 46), (257, 40), (67, 34), (340, 46)):
            self.windows(domain + 1000, domain, code)
        self.assertEqual(self.s.domain, 67)
        self.assertEqual(self.s.stats["switches"], 4)
        self.assertEqual(self.s.stats["flip_backs"], 0)

    def test_b_a_c_b_cycle_never_trips(self):
        """The cycle light_sync_sim.py's review found: B (ID 20, code 27),
        A (10, 20), C (30, 34) heard two windows each, round and round. Under
        worth_switching() against code_b it went B -> A -> C -> B (a
        flip-back) and tripped at the next return; now it stops on A."""
        for _ in range(3):
            for dev, domain, code in ((220, 20, 27), (210, 10, 20), (230, 30, 34)):
                self.windows(dev, domain, code)
        self.assertEqual(self.s.domain, 10)
        self.assertEqual(self.s.stats["switches"], 2)
        self.assertEqual((self.s.stats["flip_backs"], self.s.stats["trips"]), (0, 0))

    def test_six_domain_chain_does_not_come_round(self):
        """A chain worth_switching() against code_b alone admits at fixed
        codes, longer than left[] (4) remembers: (11, 5) -> (4, 3) by ID ->
        (167, 12) by age -> (96, 5) by ID -> (184, 13) by age -> (36, 10) by
        ID -> (11, 5) by ID. Heard round three times, it never returns to a
        domain it held."""
        chain = ((11, 5), (4, 3), (167, 12), (96, 5), (184, 13), (36, 10))
        held = []
        for _ in range(3):
            for domain, code in chain:
                self.windows(domain + 1000, domain, code)
                if not held or held[-1] != self.s.domain:
                    held.append(self.s.domain)
        self.assertEqual(len(held), len(set(held)), held)
        self.assertEqual((self.s.stats["flip_backs"], self.s.stats["trips"]), (0, 0))

    def test_busy_during_a_window_spoils_it(self):
        """A window that opened mid-hold is spoilt even if the hold ends
        before it closes."""
        for _ in range(100000):
            if self.s.step(self.now, self.LEAD, 0, True):
                break
            self.now += 50
        self.assertTrue(self.s.in_window)
        self.hear(200, 100, 0, False, 5000)
        self.now += 500
        self.s.step(self.now, self.LEAD, 0, False)  # the hold ends
        self.close_window()
        self.assertEqual(self.take(), 0)
        self.assertEqual(self.s.stats["large"], 0)

    def test_take_keeps_a_candidate_consistent(self):
        self.open_window()
        self.hear(200, 100, 0, False, 200)
        self.hear(500, 500, 4, False, 2000)
        self.close_window()
        self.assertEqual(self.take(), -100, "in-domain move")
        self.open_window()
        self.hear(500, 500, 4, False, 1900)        # we moved back 100
        self.close_window()
        self.assertEqual(self.s.domain, 500, "the move is allowed for")

    # -- lease --
    def test_lease_founds_a_new_domain_after_5_min_alone(self):
        for _ in range(2):
            self.open_window()
            self.hear(500, 500, 6, False, 0)
            self.close_window()
        self.assertEqual(self.s.domain, 500)
        self.take()
        for _ in range(0, ap.LGT_SYNC_LEASE_MS - 30000, 1000):
            self.s.step(self.now, self.LEAD, 0, False)
            self.now += 1000
        self.assertEqual(self.s.domain, 500, "within the lease")
        for _ in range(0, 40000, 1000):
            self.s.step(self.now, self.LEAD, 0, False)
            self.now += 1000
        self.assertEqual(self.s.advert(), (100, 0), "its own, age 0")
        self.assertEqual(self.take(), 0, "the same phase")

    # -- breaker --
    def test_breaker_trips_on_two_backwards_events(self):
        self.open_window()
        self.hear(200, 100, 0, False, 5000)
        self.close_window()
        self.assertEqual(self.take(), -5000)
        self.open_window()
        self.hear(200, 100, 0, False, 4000)
        self.close_window()
        self.assertEqual(self.take(), 0, "tripped: nothing")
        self.assertEqual(self.s.stats["trips"], 1)
        self.assertIsNone(self.s.advert(), "no 0xF9 while tripped")
        for _ in range(0, ap.LGT_SYNC_TRIP_MS - 1000, 1000):
            self.assertFalse(self.s.step(self.now, self.LEAD, 0, False), "no scan")
            self.now += 1000
        self.now += 1000
        self.assertTrue(self.s.step(self.now, self.LEAD, 0, False), "rejoins after 30 min")
        self.assertIsNotNone(self.s.advert())

    def test_events_10_min_apart_do_not_trip(self):
        self.open_window()
        self.hear(200, 100, 0, False, 5000)
        self.close_window()
        self.now += ap.LGT_SYNC_MEMORY_MS
        self.open_window()
        self.hear(200, 100, 0, False, 5000)
        self.close_window()
        self.assertEqual(self.s.stats["trips"], 0)
        self.assertEqual(self.take(), -5000)

    def test_flip_back_counts_and_progress_does_not(self):
        # Progress: ever older domains (twice as old each), four times.
        for k in range(4):
            for _ in range(2):
                self.open_window()
                self.hear(900 - k, 900 - k, 1 + ap.LGT_SYNC_AGE_OCTAVE * k, False, 0)
                self.close_window()
        self.assertEqual(self.s.domain, 897)
        self.assertEqual((self.s.stats["trips"], self.s.stats["flip_backs"]), (0, 0))
        for _ in range(2):
            self.open_window()
            self.hear(899, 899, ap.LGT_SYNC_AGE_MAX, False, 0)
            self.close_window()
        self.assertEqual(self.s.stats["flip_backs"], 1)
        self.assertEqual(self.s.stats["trips"], 0, "one event")
        self.open_window()
        self.hear(899, 899, ap.LGT_SYNC_AGE_MAX, False, 3000)
        self.close_window()
        self.assertEqual(self.s.stats["trips"], 1)

    def test_more_than_6_switches_in_10_min_is_an_event(self):
        for k in range(8):
            for _ in range(2):
                self.open_window()
                self.hear(900 - k, 900 - k, 1, False, 0)
                self.close_window()
        self.assertEqual(self.s.stats["switches"], 8)
        self.assertEqual(self.s.stats["trips"], 1)

    # -- follow --
    def test_follower_relays_its_mains_domain(self):
        self.assertTrue(self.s.step(self.now, self.FOLLOW, 777, False))
        self.assertIsNone(self.s.advert(), "nothing to relay yet")
        self.hear(777, 4242, 5, False, 3000)
        self.hear(888, 1, 9, False, 0)             # a better domain: not a follower's call
        self.close_window(self.FOLLOW, 777)
        self.assertEqual(self.s.advert(), (4242, 5 | ap.LGT_GROUP_RELAY))
        self.assertEqual(self.take(), 0, "never adjusts")

    def test_clock_wrap(self):
        """The caller's ms clock may wrap (uint32), as in C."""
        self.now = 0xFFFFFFFF - 3000
        self.s = ap.LightSync(100, self.now)
        self.open_window()
        self.close_window()
        self.open_window()
        self.assertEqual(self.now, 0xFFFFFFFF - 3000 + 5000)


class TestLightController(unittest.TestCase):
    """ap.LightController, the mirror of radiant_light_controller.c: the same
    cases as radiant/tests/src/test_light_controller.c, against
    ap.LightMaster as the light."""

    DEV, TT, CID, MSG_MS = 25738, 0x75, 4, 125

    def setUp(self):
        self.now = 1000

    def light(self):
        return ap.LightMaster(2, (1 << 1) | (1 << 6) | (1 << 7), battery=2,
                              device_number=self.DEV, trans_type=self.TT)

    def ctl(self, now=0, **kw):
        c = ap.LightController(self.CID, now, **kw)
        c.set_light(self.DEV, self.TT)
        return c

    @staticmethod
    def hear_light(c, now=0):
        """The light's page 1 heard (sequence 0xFF: no command yet): a
        command needs it first (settings(): refused before)."""
        c.rx(ap.encode_lgt_state(0, 2, 2, 0, seq=ap.LGT_SEQ_UNINIT), now)

    def period(self, c, lm, deliver=True):
        body = c.next(self.now)
        if body is not None:
            if deliver:
                lm.rx(body)
            c.tx_result(deliver, self.now)
        c.rx(lm.next(), self.now)
        self.now = (self.now + self.MSG_MS) & 0xFFFFFFFF

    def run_until_done(self, c, lm, limit=16):
        n = len(c.done)
        for i in range(limit):
            self.period(c, lm)
            if len(c.done) != n:
                return i + 1
        return -1

    def test_session_against_our_light(self):
        lm, c = self.light(), self.ctl(self.now)
        with self.assertRaises(RuntimeError):
            c.connect()
        self.period(c, lm)
        c.connect()
        self.assertEqual(c.body[4] >> 5, 2)
        self.assertGreater(self.run_until_done(c, lm), 0)
        self.assertEqual(c.done[-1], (ap.LGT_CTRL_CONNECT, ap.LGT_CTRL_OK))
        self.assertTrue(c.connected)
        self.assertEqual(lm.role, ap.LGT_MAIN)
        c.settings(beam=ap.LGT_BEAM_LOW, mode=6)
        with self.assertRaises(RuntimeError):
            c.settings(mode=6)
        self.assertGreater(self.run_until_done(c, lm), 0)
        self.assertEqual(c.done[-1], (ap.LGT_CTRL_SETTINGS, ap.LGT_CTRL_OK))
        self.assertEqual((lm.mode, c.state["mode"]), (6, 6))
        c.settings(beam=ap.LGT_BEAM_OFF)
        self.assertGreater(self.run_until_done(c, lm), 0)
        self.assertEqual(lm.mode, 0)
        c.disconnect()
        self.assertGreater(self.run_until_done(c, lm), 0)
        self.assertEqual(c.done[-1], (ap.LGT_CTRL_DISCONNECT, ap.LGT_CTRL_OK))
        self.assertFalse(c.connected)
        self.assertEqual(lm.role, ap.LGT_UNCONNECTED)

    def test_settings_without_connect(self):
        lm, c = self.light(), self.ctl(self.now)
        self.hear_light(c, self.now)
        c.settings(beam=ap.LGT_BEAM_LOW, mode=7)
        self.assertGreater(self.run_until_done(c, lm), 0)
        self.assertEqual(c.done[-1][1], ap.LGT_CTRL_OK)
        self.assertEqual(lm.mode, 7)
        self.assertFalse(c.connected)

    def group_light(self):
        """A RadiANT light in group sync (mode 6: mode 0 takes no part)."""
        return ap.LightMaster(2, (1 << 1) | (1 << 6) | (1 << 7), battery=2,
                              device_number=self.DEV, trans_type=self.TT,
                              group_sync=True, initial_mode=6)

    def test_group_sync_against_our_light(self):
        lm, c = self.group_light(), self.ctl(self.now)
        self.period(c, lm)
        c.connect(0)
        self.assertGreater(self.run_until_done(c, lm), 0)
        self.assertEqual(c.done[-1][1], ap.LGT_CTRL_OK)
        self.assertEqual(lm.group_role(), ap.LGT_SYNC_LEAD)
        c.group_sync(False)
        with self.assertRaises(RuntimeError):
            c.group_sync(True)
        self.assertEqual(c.body[0], ap.LGT_PAGE_GROUP_CMD)
        self.assertEqual(c.body[1], ap.LGT_INDEX_MAIN, "the whole network")
        self.assertEqual(c.body[4], c.seq)
        self.assertEqual(c.body[5], 0, "off")
        self.assertNotEqual(c.seq, c.state["seq"], "never the number page 1 shows")
        self.assertGreater(self.run_until_done(c, lm), 0, "off never confirmed")
        self.assertEqual(c.done[-1], (ap.LGT_CTRL_GROUP_SYNC, ap.LGT_CTRL_OK))
        self.assertEqual(lm.group_role(), ap.LGT_SYNC_OFF)
        self.assertEqual(lm.mode, 6, "the light kept its mode")
        c.group_sync(True)
        self.assertEqual(c.body[5], ap.LGT_GROUP_CMD_ON)
        self.assertGreater(self.run_until_done(c, lm), 0)
        self.assertEqual(c.done[-1], (ap.LGT_CTRL_GROUP_SYNC, ap.LGT_CTRL_OK))
        self.assertEqual(lm.group_role(), ap.LGT_SYNC_LEAD)
        self.assertTrue(c.connected, "still connected")

    def test_group_sync_without_connect(self):
        self.now = 0
        lm, c = self.group_light(), self.ctl(self.now)
        self.hear_light(c, self.now)
        c.group_sync(False)
        self.assertEqual(c.body[1], 0)
        self.assertGreater(self.run_until_done(c, lm), 0)
        self.assertEqual(c.done[-1][1], ap.LGT_CTRL_OK)
        self.assertEqual(lm.group_role(), ap.LGT_SYNC_OFF)
        self.assertFalse(c.connected)

    def test_group_sync_unknown_to_the_light(self):
        lm, c = self.light(), self.ctl(self.now)
        self.period(c, lm)
        c.group_sync(False)
        sends = 0
        for _ in range(80):
            if c.done:
                break
            b = c.next(self.now)
            if b is not None:
                sends += 1
                self.assertEqual(b[0], ap.LGT_PAGE_GROUP_CMD)
                self.assertFalse(lm.rx(b))
                c.tx_result(True, self.now)
            c.rx(lm.next(), self.now)
            self.now += self.MSG_MS
        self.assertEqual(c.done, [(ap.LGT_CTRL_GROUP_SYNC, ap.LGT_CTRL_FAILED)])
        self.assertEqual(sends, ap.LGT_CTRL_TRIES)
        self.assertNotEqual(lm.seq, c.seq, "echoed")
        self.assertFalse(c.busy())

    def test_failed_transfer_is_resent_unchanged(self):
        c = self.ctl()
        self.hear_light(c)
        c.settings(mode=6)
        a = c.next(0)
        self.assertIsNone(c.next(10))
        c.tx_result(False, 20)
        self.assertEqual(c.next(30), a)
        self.assertEqual(c.sends, 2)

    def test_unconfirmed_command_fails_after_its_tries(self):
        c = self.ctl()
        self.hear_light(c)
        c.settings(mode=6)
        sends = 0
        for t in range(0, 20 * ap.LGT_CTRL_CONFIRM_MS, 100):
            if c.next(t) is not None:
                sends += 1
                c.tx_result(True, t)
        self.assertEqual(sends, ap.LGT_CTRL_TRIES)
        self.assertEqual(c.done, [(ap.LGT_CTRL_SETTINGS, ap.LGT_CTRL_FAILED)])
        self.assertFalse(c.busy())

    def test_confirm_boundary_across_clock_wrap(self):
        t0 = 0xFFFFFF00
        c = self.ctl(t0)
        self.hear_light(c, t0)
        c.settings(mode=6)
        self.assertIsNotNone(c.next(t0))
        c.tx_result(True, t0 + 5)
        self.assertIsNone(c.next((t0 + ap.LGT_CTRL_CONFIRM_MS - 1) & 0xFFFFFFFF))
        self.assertIsNotNone(c.next((t0 + ap.LGT_CTRL_CONFIRM_MS) & 0xFFFFFFFF))

    def test_lost_tx_event(self):
        c = self.ctl()
        self.hear_light(c)
        c.settings(mode=6)
        self.assertIsNotNone(c.next(0))
        self.assertIsNone(c.next(ap.LGT_CTRL_CONFIRM_MS - 1))
        self.assertIsNotNone(c.next(ap.LGT_CTRL_CONFIRM_MS))
        self.assertEqual(c.sends, 2)

    def test_keepalive_timing(self):
        self.now = 0xFFFF0000
        lm, c = self.light(), self.ctl(self.now)
        self.period(c, lm)
        c.connect()
        self.assertGreater(self.run_until_done(c, lm), 0)
        t = c.last_tx
        k = ap.LGT_CTRL_KEEPALIVE_MS
        self.assertIsNone(c.next((t + k - 1) & 0xFFFFFFFF))
        body = c.next((t + k) & 0xFFFFFFFF)
        self.assertEqual(ap.decode_lgt_main_id(body)["device_number"], self.DEV)
        t = (t + k) & 0xFFFFFFFF
        c.tx_result(False, t)
        self.assertIsNone(c.next(t + 1))
        self.assertIsNotNone(c.next((t + ap.LGT_CTRL_CONFIRM_MS) & 0xFFFFFFFF))
        c.tx_result(True, t)
        self.assertEqual(len(c.done), 1)

    def test_keepalive_holds_the_light(self):
        lm, c = self.light(), self.ctl(self.now)
        self.period(c, lm)
        c.connect()
        self.assertGreater(self.run_until_done(c, lm), 0)
        for _ in range(5 * 60 * 8):
            self.period(c, lm)
        self.assertEqual(lm.role, ap.LGT_MAIN)
        self.assertTrue(c.connected)

    def test_light_leaves_on_its_own(self):
        lm, c = self.light(), self.ctl(self.now)
        self.period(c, lm)
        c.connect()
        self.assertGreater(self.run_until_done(c, lm), 0)
        for _ in range(ap.LGT_CONTROLLER_TIMEOUT_MSGS + 5):
            c.rx(lm.next(), self.now)
        self.assertEqual(lm.role, ap.LGT_UNCONNECTED)
        self.assertFalse(c.connected)
        self.assertIsNone(c.next(self.now + 60000))

    def test_sequence_numbers(self):
        c = self.ctl()
        c.rx(ap.encode_lgt_state(0, 2, 2, 0, seq=0), 0)
        c.settings(mode=6)
        self.assertEqual(c.seq, 1)
        c.lost()
        with self.assertRaises(RuntimeError):
            c.settings(mode=6)        # lost: no page 1 to step past until heard again
        c.rx(ap.encode_lgt_state(0, 2, 2, 0, seq=1), 0)
        c.next_seq = 254
        c.settings(mode=6)
        self.assertEqual(c.seq, 254)
        c.lost()
        c.rx(ap.encode_lgt_state(0, 2, 2, 0, seq=254), 0)
        c.settings(mode=6)
        self.assertEqual(c.seq, 0)

    def test_command_waits_for_page1(self):
        """Before the light's page 1 a command could take the number an old
        echo still shows and be confirmed without arriving: refused (C:
        -EAGAIN), as a Connect is, and nothing is used up."""
        c = self.ctl()
        with self.assertRaises(RuntimeError):
            c.settings(mode=6)
        with self.assertRaises(RuntimeError):
            c.group_sync(False)
        self.assertFalse(c.busy())
        self.assertIsNone(c.next(0), "nothing sent")
        self.assertEqual(c.next_seq, 0, "no number used up")
        c.rx(ap.encode_lgt_state(0, 2, 2, 0, seq=0), 0)
        c.settings(mode=6)
        self.assertEqual(c.seq, 1, "steps past the 0 the light shows")
        c = self.ctl()
        c.rx(ap.encode_lgt_state(0, 2, 2, 0, seq=0), 0)
        c.group_sync(True)
        self.assertEqual((c.body[0], c.seq), (ap.LGT_PAGE_GROUP_CMD, 1))

    def test_relayed_page1_is_ignored(self):
        c = self.ctl()
        c.rx(ap.encode_lgt_state(1, 2, 2, 0, seq=9), 0)
        self.assertTrue(c.seen_main)
        c.settings(mode=6)
        c.next(0)
        c.rx(ap.encode_lgt_state(2, 2, 2, 0, seq=c.seq), 1)
        self.assertTrue(c.busy())
        self.assertEqual(c.state["light_index"], 1)
        c = self.ctl()
        c.rx(ap.encode_lgt_state(2, 2, 2, 0, seq=9), 0)
        self.assertEqual(c.state["light_index"], 2, "its own, a secondary")
        for i in (0, 1, 2):
            c.rx(ap.encode_lgt_state(i, 2, 2, 0, seq=9), 0)
        self.assertEqual(c.state["light_index"], 1, "a main now: index 2 relayed")

    def test_counts_and_refusals(self):
        self.net()
        self.net_period()
        self.c.connect_main(0, 9)
        self.assertGreater(self.net_until_done(80), 0)   # 4 tries, 2 s apart
        self.assertEqual(self.c.done[-1], (ap.LGT_CTRL_CONNECT, ap.LGT_CTRL_FAILED))
        for _ in range(8):
            if self.c.max_secondaries:
                break
            self.net_period()
        self.assertEqual(self.c.max_secondaries, ap.LGT_MAX_SECONDARIES)
        with self.assertRaises(ValueError):
            self.c.connect_main(0, 9)
        self.form_net()
        self.assertEqual(self.c.n_secondaries, 1)
        with self.assertRaises(ValueError):
            self.c.connect_main(0, 0)
        with self.assertRaises(ValueError):
            self.c.connect(0)
        self.c.connect_main(0, 1)
        self.assertGreater(self.net_until_done(), 0)
        self.assertEqual(self.c.done[-1], (ap.LGT_CTRL_CONNECT, ap.LGT_CTRL_OK))
        with self.assertRaises(ValueError):
            self.c2.settings(light_index=1, mode=6)
        seq = self.c2.next_seq
        with self.assertRaises(ValueError):
            self.c2.settings(light_index=2, mode=16)
        self.assertEqual(self.c2.next_seq, seq)

    def test_lost_light_and_arguments(self):
        c = self.ctl()
        with self.assertRaises(ValueError):
            c.connect(4)          # the argument first, as the C (-EINVAL)
        with self.assertRaises(ValueError):
            ap.LightController(4, keepalive_ms=30000)
        with self.assertRaises(ValueError):
            ap.LightController(4, keepalive_ms=1000, confirm_ms=1000)
        c = ap.LightController(4)
        with self.assertRaises(RuntimeError):
            c.connect()
        with self.assertRaises(ValueError):
            c.set_light(0, 0x75)
        with self.assertRaises(ValueError):
            c.settings(light_index=2)   # another light's index, not a main
        c = self.ctl()
        self.hear_light(c)
        c.settings(light_index=1, mode=6)
        c.next(0)
        c.lost()
        self.assertEqual(c.done, [(ap.LGT_CTRL_SETTINGS, ap.LGT_CTRL_LOST)])
        c.tx_result(False, 5)
        self.assertIsNone(c.next(6))
        self.assertEqual(len(c.done), 1)

    # -- L3: a second light and its controller, on their own channel --
    DEV2, TT2 = 59429, 0xF5

    def net(self):
        self.lm = self.light()
        self.lm2 = ap.LightMaster(2, (1 << 1) | (1 << 6) | (1 << 7), battery=2,
                                  device_number=self.DEV2, trans_type=self.TT2)
        self.c = self.ctl(self.now)
        self.c2 = ap.LightController(self.CID, self.now)
        self.c2.set_light(self.DEV2, self.TT2)
        self.c2_sends = 0

    def _send(self, c, lm):
        body = c.next(self.now)
        if body is not None:
            lm.rx(body)
            c.tx_result(True, self.now)
            return 1
        return 0

    def net_period(self):
        self._send(self.c, self.lm)
        self.c2_sends += self._send(self.c2, self.lm2)
        self.lm.action()
        self.lm2.action()
        # The main may still owe disconnects after it left (no role test).
        if self.lm2.role == ap.LGT_SECONDARY:
            r = self.lm.next_shared()
            if r is not None:
                body = r[0]
                if body[0] in (0, self.lm2.index):
                    self.lm2.rx_shared(body)
                if body[0] == self.lm2.index:
                    reply = self.lm2.next_shared()
                    if reply is not None:
                        self.lm.rx_shared(reply[0])
        self.lm.action()
        self.lm2.action()
        self.c.rx(self.lm.next(), self.now)
        self.c2.rx(self.lm2.next(), self.now)
        self.lm.tick()
        self.lm2.tick()
        self.now = (self.now + self.MSG_MS) & 0xFFFFFFFF

    def net_until_done(self, limit=16):
        n = len(self.c.done) + len(self.c2.done)
        for i in range(limit):
            self.net_period()
            if len(self.c.done) + len(self.c2.done) != n:
                return i + 1
        return -1

    def form_net(self):
        self.net_period()
        self.c.connect_main(3, 1)
        self.assertEqual(self.c.body[1:3], bytes([1, 1]))
        self.assertGreater(self.net_until_done(), 0)
        self.assertEqual(self.c.done[-1], (ap.LGT_CTRL_CONNECT, ap.LGT_CTRL_OK))
        self.assertEqual(self.c.role, ap.LGT_CTRL_ROLE_MAIN)
        self.assertEqual(self.lm.role, ap.LGT_MAIN)
        self.c2.connect_secondary(3, 2, self.DEV, self.TT)
        self.assertEqual(self.c2.body, bytes.fromhex("2102FF04588A6476"))
        self.assertGreater(self.net_until_done(), 0)
        self.assertEqual(self.c2.done[-1], (ap.LGT_CTRL_CONNECT, ap.LGT_CTRL_OK))
        self.assertEqual((self.c2.role, self.c2.own_index),
                         (ap.LGT_CTRL_ROLE_SECONDARY, 2))
        self.assertEqual((self.lm2.role, self.lm2.index, self.lm2.main_device),
                         (ap.LGT_SECONDARY, 2, self.DEV))

    def test_network_formed_like_the_edge(self):
        self.net()
        self.form_net()
        with self.assertRaises(ValueError):
            self.c2.connect_main(0, 1)
        with self.assertRaises(ValueError):
            self.c.connect_secondary(0, 2, self.DEV2, self.TT2)
        main_mode = self.lm.mode
        self.c.settings(light_index=2, beam=ap.LGT_BEAM_LOW, mode=6)
        self.assertEqual(self.c.target, 2)
        self.assertGreater(self.net_until_done(48), 0)
        self.assertEqual(self.c.done[-1], (ap.LGT_CTRL_SETTINGS, ap.LGT_CTRL_OK))
        self.assertEqual((self.lm2.mode, self.lm.mode), (6, main_mode))
        self.assertEqual(self.c.state["light_index"], 1)
        with self.assertRaises(ValueError):
            self.c2.settings(light_index=3, mode=7)
        self.c2.settings(light_index=2, beam=ap.LGT_BEAM_LOW, mode=7)
        self.assertEqual(self.c2.target, 0)
        self.assertGreater(self.net_until_done(), 0)
        self.assertEqual(self.c2.done[-1], (ap.LGT_CTRL_SETTINGS, ap.LGT_CTRL_OK))
        self.assertEqual(self.lm2.mode, 7)

    def test_keepalive_from_the_main_only(self):
        self.net()
        self.form_net()
        sends = self.c2_sends
        for _ in range(200):
            self.net_period()
        self.assertEqual(self.c2_sends, sends)
        self.assertTrue(self.c2.connected)
        self.assertEqual(self.lm2.role, ap.LGT_SECONDARY)
        later = self.now + ap.LGT_CTRL_KEEPALIVE_MS
        self.assertIsNone(self.c2.next(later))
        self.assertEqual(self.c.next(later)[0], ap.PAGE_LGT_MAIN_ID)

    def test_grow_and_own_index(self):
        self.net()
        self.form_net()
        self.c.connect_main(0, 2)
        self.assertEqual(self.c.body[2], 2)
        self.assertGreater(self.net_until_done(), 0)
        self.assertEqual(self.c.done[-1], (ap.LGT_CTRL_CONNECT, ap.LGT_CTRL_OK))
        self.assertEqual(len(self.lm.secondaries), 2)
        self.assertEqual(self.c2.state["light_index"], 2)
        with self.assertRaises(ValueError):
            self.c.connect_main(0, 63)
        self.c.disconnect()
        self.assertGreater(self.net_until_done(), 0)
        self.assertEqual(self.c.done[-1], (ap.LGT_CTRL_DISCONNECT, ap.LGT_CTRL_OK))
        self.assertEqual(self.c.role, 0)
        for _ in range(48):
            if not self.c2.connected:
                break
            self.net_period()
        self.assertFalse(self.c2.connected)
        self.assertEqual((self.c2.role, self.c2.own_index), (0, 0))

    def test_net_plan(self):
        now = 100000
        l = [dict(device_number=100 + i, trans_type=0, light_index=0,
                  rssi=-70 + 5 * i, max_secondaries=0, changed_ms=0) for i in range(3)]
        self.assertEqual(ap.lgt_net_plan([], now)["kind"], ap.LGT_PLAN_NONE)
        with self.assertRaises(ValueError):
            ap.lgt_net_plan(l * 6, now)
        p = ap.lgt_net_plan(l, now)
        self.assertEqual((p["kind"], p["main"], p["secondary"]), (ap.LGT_PLAN_FORM, 2, [0, 1]))
        for d in l:
            d["rssi"] = ap.LGT_RSSI_NONE
        self.assertEqual(ap.lgt_net_plan(l, now)["main"], 0)
        l[0]["max_secondaries"] = 1
        self.assertEqual(ap.lgt_net_plan(l, now)["main"], 1)
        l[1]["max_secondaries"] = l[2]["max_secondaries"] = 1
        p = ap.lgt_net_plan(l, now)
        self.assertEqual((p["main"], p["secondary"]), (0, [1]))
        l[1]["light_index"], l[1]["changed_ms"] = 2, now - 4999
        self.assertEqual(ap.lgt_net_plan(l, now)["kind"], ap.LGT_PLAN_WAIT)
        l[1]["changed_ms"] = 0xFFFFFFFF - 100
        self.assertEqual(ap.lgt_net_plan(l, 4000)["kind"], ap.LGT_PLAN_WAIT)
        l[1]["changed_ms"] = now - 5000
        p = ap.lgt_net_plan(l, now)
        self.assertEqual((p["kind"], p["main"]), (ap.LGT_PLAN_ASK_MAIN, 1))
        l[2]["light_index"] = 1
        p = ap.lgt_net_plan(l, now)
        self.assertEqual((p["kind"], p["main"]), (ap.LGT_PLAN_JOIN, 2))
        l[0]["light_index"], l[0]["changed_ms"] = 3, now
        self.assertEqual(ap.lgt_net_plan(l, now)["kind"], ap.LGT_PLAN_JOIN)


if __name__ == "__main__":
    unittest.main()
