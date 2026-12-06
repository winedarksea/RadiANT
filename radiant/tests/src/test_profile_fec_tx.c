/*
 * SPDX-License-Identifier: Apache-2.0
 *
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_fec.h>
#include <radiant/radiant_profile_fec_tx.h>
#include <radiant/radiant_profile_sched.h>

/* ── Grade and incline ──────────────────────────────────────────────────── */

ZTEST(radiant_profile_fec_tx, test_grade_bias_at_all_three_landmarks)
{
	bool valid = false;

	/* SS8.8.4.1: Grade% = raw x 0.01 - 200.00. The bottom of the range,
	 * flat, and the top. 0x4E20 is the one that matters in practice and
	 * the other two are what catch a sign error that happens to be zero at
	 * the middle. */
	zassert_equal(radiant_profile_fec_grade_to_centi_pct(0x0000u, &valid), -20000);
	zassert_true(valid, NULL);

	zassert_equal(radiant_profile_fec_grade_to_centi_pct(0x4E20u, &valid), 0);
	zassert_true(valid, NULL);

	zassert_equal(radiant_profile_fec_grade_to_centi_pct(0x9C40u, &valid), 20000,
		      NULL);
	zassert_true(valid, NULL);

	/* +3.00 %, the grade the bench procedure sends. */
	zassert_equal(radiant_profile_fec_grade_to_centi_pct(0x4F4Cu, &valid), 300,
		      NULL);
}

ZTEST(radiant_profile_fec_tx, test_grade_sentinel_is_flat_not_an_error)
{
	bool valid = true;

	/* SS8.8.4.1: an FE receiving 0xFFFF assumes flat ground. Reporting an
	 * error and holding the previous grade would leave a treadmill
	 * climbing because the controller went quiet. */
	zassert_equal(radiant_profile_fec_grade_to_centi_pct(RADIANT_PROFILE_FEC_GRADE_INVALID,
						     &valid),
		      0, NULL);
	zassert_false(valid, NULL);
}

ZTEST(radiant_profile_fec_tx, test_grade_just_above_span_clamps_to_top)
{
	bool valid = false;

	/* 40001 is one past SS8.8.4.1's +200.00 %. It is not the sentinel,
	 * so it stays valid, and it lands on the edge rather than +200.01 %. */
	zassert_equal(radiant_profile_fec_grade_to_centi_pct(40001u, &valid), 20000,
		      NULL);
	zassert_true(valid, NULL);
}

ZTEST(radiant_profile_fec_tx, test_grade_largest_non_sentinel_clamps_to_top)
{
	bool valid = false;

	/* 0xFFFE is the last value before the sentinel. Unbounded it read as
	 * +455.34 %, which any ANT+ transmitter could send a treadmill. */
	zassert_equal(radiant_profile_fec_grade_to_centi_pct(0xFFFEu, &valid), 20000,
		      NULL);
	zassert_true(valid, NULL);
}

ZTEST(radiant_profile_fec_tx, test_grade_round_trips_and_clamps)
{
	bool valid;

	zassert_equal(radiant_profile_fec_centi_pct_to_grade(0), 20000u, NULL);
	zassert_equal(radiant_profile_fec_centi_pct_to_grade(300), 0x4F4Cu, NULL);
	zassert_equal(radiant_profile_fec_centi_pct_to_grade(-20000), 0u, NULL);
	zassert_equal(radiant_profile_fec_centi_pct_to_grade(20000), 40000u, NULL);

	/* Outside the representable span the answer is the edge, not a wrap.
	 * A wrapped +250 % would come back as a steep descent. */
	zassert_equal(radiant_profile_fec_centi_pct_to_grade(25000), 40000u, NULL);
	zassert_equal(radiant_profile_fec_centi_pct_to_grade(-25000), 0u, NULL);

	zassert_equal(radiant_profile_fec_grade_to_centi_pct(
			      radiant_profile_fec_centi_pct_to_grade(-4200), &valid),
		      -4200, NULL);
	zassert_true(valid, NULL);
}

ZTEST(radiant_profile_fec_tx, test_incline_and_grade_use_different_sentinels)
{
	struct radiant_profile_fec_settings in;
	struct radiant_profile_fec_settings out;
	uint8_t                     body[8];

	memset(&in, 0, sizeof(in));
	in.incline_valid = false;
	in.state = RADIANT_PROFILE_FEC_STATE_READY;

	zassert_equal(radiant_profile_fec_encode_settings(&in, body), 0, NULL);
	/* 0x7FFF, the largest positive sint16 - NOT grade's 0xFFFF, which read
	 * as an incline is -0.01 % and would display as very nearly flat. */
	zassert_equal(body[4], 0xFFu, NULL);
	zassert_equal(body[5], 0x7Fu, NULL);

	zassert_equal(radiant_profile_fec_decode_settings(body, &out), 0, NULL);
	zassert_false(out.incline_valid, NULL);

	/* And the mirror: 0xFFFF in the incline field is a real -0.01 %, not
	 * "absent". This is the reading a grade habit gets wrong. */
	body[4] = 0xFFu;
	body[5] = 0xFFu;
	zassert_equal(radiant_profile_fec_decode_settings(body, &out), 0, NULL);
	zassert_true(out.incline_valid, NULL);
	zassert_equal(out.incline_centi_pct, -1, NULL);
}

ZTEST(radiant_profile_fec_tx, test_settings_incline_round_trip_and_range)
{
	struct radiant_profile_fec_settings in;
	struct radiant_profile_fec_settings out;
	uint8_t                     body[8];

	memset(&in, 0, sizeof(in));
	in.incline_valid = true;
	in.incline_centi_pct = 300; /* the +3.00 % of the bench procedure */
	in.cycle_length_valid = true;
	in.cycle_length_cm = 120u; /* 1.20 m stride */
	in.resistance_valid = false;
	in.state = RADIANT_PROFILE_FEC_STATE_IN_USE;
	in.lap_toggle = true;

	zassert_equal(radiant_profile_fec_encode_settings(&in, body), 0, NULL);
	zassert_equal(body[0], RADIANT_PROFILE_FEC_PAGE_SETTINGS, NULL);
	zassert_equal(body[4], 0x2Cu, NULL); /* 300 = 0x012C, little-endian */
	zassert_equal(body[5], 0x01u, NULL);

	zassert_equal(radiant_profile_fec_decode_settings(body, &out), 0, NULL);
	zassert_true(out.incline_valid, NULL);
	zassert_equal(out.incline_centi_pct, 300, NULL);
	zassert_equal(out.cycle_length_cm, 120u, NULL);
	zassert_false(out.resistance_valid, NULL);
	zassert_equal(out.state, RADIANT_PROFILE_FEC_STATE_IN_USE, NULL);
	zassert_true(out.lap_toggle, NULL);

	/* Negative incline, the descent case, and the one a two's complement
	 * mistake turns into +655 %. */
	in.incline_centi_pct = -250;
	zassert_equal(radiant_profile_fec_encode_settings(&in, body), 0, NULL);
	zassert_equal(radiant_profile_fec_decode_settings(body, &out), 0, NULL);
	zassert_equal(out.incline_centi_pct, -250, NULL);

	/* SS10.1.2.1's +-100.00 % is refused by the codec rather than
	 * truncated - a truncated incline is a number a head unit displays
	 * without complaint. */
	in.incline_centi_pct = 10001;
	zassert_equal(radiant_profile_fec_encode_settings(&in, body), -EINVAL, NULL);
}

/* ── Page 16, against the decoder that already exists ───────────────────── */

ZTEST(radiant_profile_fec_tx, test_general_page_round_trips_through_the_decoder)
{
	struct radiant_profile_fec_general in;
	struct radiant_profile_fec_general out;
	uint8_t                    body[8];

	memset(&in, 0, sizeof(in));
	in.equipment_type = RADIANT_PROFILE_FEC_TYPE_TREADMILL;
	in.elapsed_time_qs = 40u;  /* 10.0 s */
	in.distance_m = 100u;
	in.distance_valid = true;
	in.speed_mm_s = 3000u;     /* 3.000 m/s, a brisk run */
	in.speed_valid = true;
	in.speed_virtual = false;
	in.heart_rate_bpm = 150u;
	in.heart_rate_valid = true;
	in.hr_source = RADIANT_PROFILE_FEC_HR_SRC_ANTPLUS;
	in.state = RADIANT_PROFILE_FEC_STATE_IN_USE;
	in.lap_toggle = false;

	zassert_equal(radiant_profile_fec_encode_general(&in, body), 0, NULL);
	zassert_equal(body[0], RADIANT_PROFILE_FEC_PAGE_GENERAL, NULL);
	zassert_equal(body[1], RADIANT_PROFILE_FEC_TYPE_TREADMILL, NULL);
	zassert_equal(body[4], 0xB8u, NULL); /* 3000 = 0x0BB8 LE */
	zassert_equal(body[5], 0x0Bu, NULL);
	/* caps 0x5 = HR source 1 + distance enabled; state 3 in the high
	 * nibble, lap toggle clear. */
	zassert_equal(body[7], 0x35u, NULL);

	zassert_equal(radiant_profile_fec_decode_general(body, &out), 0, NULL);
	zassert_equal(out.equipment_type, in.equipment_type, NULL);
	zassert_equal(out.elapsed_time_qs, in.elapsed_time_qs, NULL);
	zassert_equal(out.distance_m, in.distance_m, NULL);
	zassert_true(out.distance_valid, NULL);
	zassert_equal(out.speed_mm_s, in.speed_mm_s, NULL);
	zassert_true(out.speed_valid, NULL);
	zassert_equal(out.heart_rate_bpm, in.heart_rate_bpm, NULL);
	zassert_equal(out.hr_source, RADIANT_PROFILE_FEC_HR_SRC_ANTPLUS, NULL);
	zassert_equal(out.state, RADIANT_PROFILE_FEC_STATE_IN_USE, NULL);
	zassert_false(out.lap_toggle, NULL);
}

ZTEST(radiant_profile_fec_tx, test_general_page_sentinels_come_from_the_flags)
{
	struct radiant_profile_fec_general in;
	struct radiant_profile_fec_general out;
	uint8_t                    body[8];

	memset(&in, 0, sizeof(in));
	in.equipment_type = RADIANT_PROFILE_FEC_TYPE_TREADMILL;
	in.distance_m = 255u;      /* a real 255 m */
	in.distance_valid = false; /* ... that the machine does not report */
	in.speed_mm_s = 1234u;
	in.speed_valid = false;
	in.heart_rate_bpm = 60u;
	in.heart_rate_valid = false;
	in.state = RADIANT_PROFILE_FEC_STATE_READY;

	zassert_equal(radiant_profile_fec_encode_general(&in, body), 0, NULL);
	zassert_equal(body[4], 0xFFu, NULL);
	zassert_equal(body[5], 0xFFu, NULL);
	zassert_equal(body[6], 0xFFu, NULL);
	/* SS8.5.2.3: distance has no invalid value, only an enable bit. Byte 3
	 * goes out unchanged; zeroing it here would be inventing a sentinel
	 * the document does not have. */
	zassert_equal(body[3], 255u, NULL);
	zassert_equal(body[7] & (1u << 2), 0u);

	zassert_equal(radiant_profile_fec_decode_general(body, &out), 0, NULL);
	zassert_false(out.speed_valid, NULL);
	zassert_false(out.heart_rate_valid, NULL);
	zassert_false(out.distance_valid, NULL);
}

ZTEST(radiant_profile_fec_tx, test_fe_state_nibble_inside_a_nibble)
{
	struct radiant_profile_fec_general in;
	struct radiant_profile_fec_general out;
	uint8_t                    body[8];

	memset(&in, 0, sizeof(in));
	in.equipment_type = RADIANT_PROFILE_FEC_TYPE_TREADMILL;
	in.state = RADIANT_PROFILE_FEC_STATE_IN_USE;
	in.lap_toggle = true;
	in.hr_source = RADIANT_PROFILE_FEC_HR_SRC_INVALID;

	zassert_equal(radiant_profile_fec_encode_general(&in, body), 0, NULL);
	/* Table 8-10: bits 0-2 of the HIGH nibble are the state, bit 3 of it
	 * is the lap toggle. IN_USE with the toggle set is 0xB in the high
	 * nibble, never 0x3 with the toggle written somewhere else. */
	zassert_equal((body[7] >> 4) & 0x0Fu, 0x0Bu, NULL);

	zassert_equal(radiant_profile_fec_decode_general(body, &out), 0, NULL);
	zassert_equal(out.state, RADIANT_PROFILE_FEC_STATE_IN_USE);
	zassert_true(out.lap_toggle, NULL);

	/* A caller handing in a state that does not fit three bits must not
	 * set the lap toggle as a side effect. */
	in.state = 0x0Fu;
	in.lap_toggle = false;
	zassert_equal(radiant_profile_fec_encode_general(&in, body), 0, NULL);
	zassert_equal(body[7] & 0x80u, 0u, NULL);
}

/* ── Pages 19, 54 and 71 ────────────────────────────────────────────────── */

ZTEST(radiant_profile_fec_tx, test_treadmill_page_round_trip)
{
	struct radiant_profile_fec_treadmill in;
	struct radiant_profile_fec_treadmill out;
	uint8_t                      body[8];

	memset(&in, 0, sizeof(in));
	in.cadence_strides_min = 85u; /* 170 steps per minute */
	in.cadence_valid = true;
	in.neg_vertical_dm = 12u;
	in.pos_vertical_dm = 47u;
	in.capabilities = RADIANT_PROFILE_FEC_TREADMILL_CAP_POS_VERTICAL;
	in.state = RADIANT_PROFILE_FEC_STATE_IN_USE;

	zassert_equal(radiant_profile_fec_encode_treadmill(&in, body), 0, NULL);
	zassert_equal(body[0], RADIANT_PROFILE_FEC_PAGE_TREADMILL, NULL);
	zassert_equal(body[1], 0xFFu, NULL);
	zassert_equal(body[2], 0xFFu, NULL);
	zassert_equal(body[3], 0xFFu, NULL);
	zassert_equal(body[4], 85u, NULL);

	zassert_equal(radiant_profile_fec_decode_treadmill(body, &out), 0, NULL);
	zassert_equal(out.cadence_strides_min, 85u, NULL);
	zassert_true(out.cadence_valid, NULL);
	zassert_equal(out.neg_vertical_dm, 12u, NULL);
	zassert_equal(out.pos_vertical_dm, 47u, NULL);
	zassert_equal(out.capabilities, RADIANT_PROFILE_FEC_TREADMILL_CAP_POS_VERTICAL,
		      NULL);
	zassert_equal(out.state, RADIANT_PROFILE_FEC_STATE_IN_USE, NULL);

	/* 0xFF cadence is the sentinel; 0 is a real standing rider. */
	in.cadence_valid = false;
	zassert_equal(radiant_profile_fec_encode_treadmill(&in, body), 0, NULL);
	zassert_equal(body[4], 0xFFu, NULL);
	in.cadence_valid = true;
	in.cadence_strides_min = 0u;
	zassert_equal(radiant_profile_fec_encode_treadmill(&in, body), 0, NULL);
	zassert_equal(radiant_profile_fec_decode_treadmill(body, &out), 0, NULL);
	zassert_true(out.cadence_valid, NULL);
	zassert_equal(out.cadence_strides_min, 0u, NULL);
}

ZTEST(radiant_profile_fec_tx, test_capabilities_declares_simulation_mode)
{
	struct radiant_profile_fec_capabilities in;
	struct radiant_profile_fec_capabilities out;
	uint8_t                         body[8];

	memset(&in, 0, sizeof(in));
	in.capabilities = RADIANT_PROFILE_FEC_CAP_SIMULATION;
	in.max_resistance_valid = false;

	zassert_equal(radiant_profile_fec_encode_capabilities(&in, body), 0, NULL);
	zassert_equal(body[0], RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, NULL);
	zassert_equal(body[5], 0xFFu, NULL);
	zassert_equal(body[6], 0xFFu, NULL);
	/* Bit 2, and only bit 2. This is what unlocks page 51 - a controller
	 * that reads this byte with the bit clear never sends a track
	 * resistance command at all. */
	zassert_equal(body[7], 0x04u, NULL);

	zassert_equal(radiant_profile_fec_decode_capabilities(body, &out), 0, NULL);
	zassert_false(out.max_resistance_valid, NULL);
	zassert_true((out.capabilities & RADIANT_PROFILE_FEC_CAP_SIMULATION) != 0u,
		     NULL);
}

ZTEST(radiant_profile_fec_tx, test_command_status_echoes_the_command_bytes_in_place)
{
	struct radiant_profile_fec_cmd_status in;
	struct radiant_profile_fec_cmd_status out;
	uint8_t                       command[8];
	uint8_t                       body[8];

	/* A page 51 asking for +3.00 %: raw 20300 = 0x4F4C, at bytes 5-6. */
	memset(command, 0xFFu, sizeof(command));
	command[0] = RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE;
	command[5] = 0x4Cu;
	command[6] = 0x4Fu;
	command[7] = 0xFFu;

	memset(&in, 0, sizeof(in));
	in.last_command = RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE;
	in.sequence = 7u;
	in.status = RADIANT_PROFILE_FEC_CMD_STATUS_PASS;
	memcpy(in.data, &command[4], sizeof(in.data));

	zassert_equal(radiant_profile_fec_encode_cmd_status(&in, body), 0, NULL);
	zassert_equal(body[0], RADIANT_PROFILE_FEC_PAGE_CMD_STATUS, NULL);
	zassert_equal(body[1], RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE, NULL);
	zassert_equal(body[2], 7u, NULL);
	zassert_equal(body[3], RADIANT_PROFILE_FEC_CMD_STATUS_PASS, NULL);
	/* THE ECHO KEEPS THE COMMAND'S OWN BYTE POSITIONS. A controller reads
	 * the grade back at bytes 5-6, exactly where it wrote it; re-packing
	 * it to bytes 4-5 here is the mistake this case exists to catch. */
	zassert_equal(body[5], 0x4Cu, NULL);
	zassert_equal(body[6], 0x4Fu, NULL);

	zassert_equal(radiant_profile_fec_decode_cmd_status(body, &out), 0, NULL);
	zassert_equal(out.sequence, 7u, NULL);
	zassert_equal(out.status, RADIANT_PROFILE_FEC_CMD_STATUS_PASS, NULL);
	zassert_mem_equal(out.data, in.data, sizeof(out.data), NULL);
}

/* ── The control pages ──────────────────────────────────────────────────── */

ZTEST(radiant_profile_fec_tx, test_track_resistance_decodes_grade_and_keeps_byte_7)
{
	struct radiant_profile_fec_cmd_track_resistance out;
	uint8_t                                 body[8];

	memset(body, 0xFFu, sizeof(body));
	body[0] = RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE;
	body[5] = 0x4Cu; /* 20300 -> +3.00 % */
	body[6] = 0x4Fu;
	body[7] = 0x41u; /* a rolling resistance a treadmill must ignore */

	zassert_equal(radiant_profile_fec_decode_track_resistance(body, &out), 0, NULL);
	zassert_true(out.grade_valid, NULL);
	zassert_equal(out.grade_centi_pct, 300, NULL);
	zassert_equal(out.rolling_resistance, 0x41u);
	zassert_true(out.rolling_resistance_valid, NULL);

	/* The flat-ground sentinel. */
	body[5] = 0xFFu;
	body[6] = 0xFFu;
	zassert_equal(radiant_profile_fec_decode_track_resistance(body, &out), 0, NULL);
	zassert_false(out.grade_valid, NULL);
	zassert_equal(out.grade_centi_pct, 0, NULL);
}

ZTEST(radiant_profile_fec_tx, test_wind_resistance_speed_is_biased_by_127)
{
	struct radiant_profile_fec_cmd_wind_resistance out;
	uint8_t                                body[8];

	memset(body, 0xFFu, sizeof(body));
	body[0] = RADIANT_PROFILE_FEC_PAGE_WIND_RESISTANCE;
	body[5] = 0x33u;
	body[6] = 127u; /* a still day, not 127 km/h */
	body[7] = 0x64u;

	zassert_equal(radiant_profile_fec_decode_wind_resistance(body, &out), 0, NULL);
	zassert_equal(out.wind_speed_kph, 0, NULL);
	zassert_true(out.wind_speed_valid, NULL);
	zassert_equal(out.coefficient_centi, 0x33u, NULL);
	zassert_equal(out.drafting_centi, 0x64u, NULL);

	body[6] = 0u; /* the strongest headwind the field can express */
	zassert_equal(radiant_profile_fec_decode_wind_resistance(body, &out), 0, NULL);
	zassert_equal(out.wind_speed_kph, -127, NULL);
}

ZTEST(radiant_profile_fec_tx, test_the_other_control_pages)
{
	struct radiant_profile_fec_cmd_basic_resistance basic;
	struct radiant_profile_fec_cmd_target_power     power;
	struct radiant_profile_fec_cmd_user_config      user;
	struct radiant_profile_fec_cmd_request          request;
	uint8_t                                 body[8];

	memset(body, 0xFFu, sizeof(body));
	body[0] = RADIANT_PROFILE_FEC_PAGE_BASIC_RESISTANCE;
	body[7] = 40u; /* 20.0 % in 0.5 % units */
	zassert_equal(radiant_profile_fec_decode_basic_resistance(body, &basic), 0,
		      NULL);
	zassert_equal(basic.resistance_half_pct, 40u, NULL);

	memset(body, 0xFFu, sizeof(body));
	body[0] = RADIANT_PROFILE_FEC_PAGE_TARGET_POWER;
	body[6] = 0x20u; /* 800 quarter-watts = 200 W */
	body[7] = 0x03u;
	zassert_equal(radiant_profile_fec_decode_target_power(body, &power), 0, NULL);
	zassert_equal(power.power_quarter_w, 800u, NULL);

	memset(body, 0xFFu, sizeof(body));
	body[0] = RADIANT_PROFILE_FEC_PAGE_USER_CONFIG;
	body[1] = 0x70u; /* 7500 x 0.01 kg = 75.00 kg */
	body[2] = 0x1Du;
	zassert_equal(radiant_profile_fec_decode_user_config(body, &user), 0, NULL);
	zassert_true(user.user_weight_valid, NULL);
	zassert_equal(user.user_weight_10g, 7536u, NULL);

	memset(body, 0xFFu, sizeof(body));
	body[0] = RADIANT_PROFILE_FEC_PAGE_REQUEST;
	body[5] = 0x02u; /* transmit twice, not acknowledged */
	body[6] = RADIANT_PROFILE_FEC_PAGE_CAPABILITIES;
	body[7] = RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE;
	zassert_equal(radiant_profile_fec_decode_request(body, &request), 0, NULL);
	zassert_false(request.acknowledged, NULL);
	zassert_equal(request.tx_count, 2u, NULL);
	zassert_equal(request.page, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, NULL);

	body[5] = 0x80u; /* the ack bit, with a count of zero under it */
	zassert_equal(radiant_profile_fec_decode_request(body, &request), 0, NULL);
	zassert_true(request.acknowledged, NULL);
	zassert_equal(request.tx_count, 0u, NULL);
}

ZTEST(radiant_profile_fec_tx, test_decoders_decline_the_wrong_page_and_nulls)
{
	struct radiant_profile_fec_settings   settings;
	struct radiant_profile_fec_treadmill  treadmill;
	struct radiant_profile_fec_cmd_status status;
	uint8_t                       body[8];

	memset(body, 0u, sizeof(body));
	body[0] = RADIANT_PROFILE_FEC_PAGE_TREADMILL;
	zassert_equal(radiant_profile_fec_decode_settings(body, &settings), -EINVAL,
		      NULL);
	body[0] = RADIANT_PROFILE_FEC_PAGE_SETTINGS;
	zassert_equal(radiant_profile_fec_decode_treadmill(body, &treadmill), -EINVAL,
		      NULL);
	zassert_equal(radiant_profile_fec_decode_cmd_status(body, &status), -EINVAL,
		      NULL);

	zassert_equal(radiant_profile_fec_encode_general(NULL, body), -EINVAL, NULL);
	zassert_equal(radiant_profile_fec_decode_settings(NULL, &settings), -EINVAL,
		      NULL);
	zassert_equal(radiant_profile_fec_decode_treadmill(body, NULL), -EINVAL, NULL);
}

/* ── The interleave, which is the whole point of the master ─────────────── */

/*
 * SS10.1's rules are stated as "at least once every N messages", which is a
 * property of the WORST gap over a long run and not of any one cycle. 264
 * messages is a little over four common-page cycles (65 each), which is the
 * shortest run in which every rule has been exercised more than once.
 */
#define RUN_MESSAGES 264u

struct run_result {
	uint8_t  page[RUN_MESSAGES];
	uint32_t common_80_at[8];
	uint32_t n_common_80;
	uint32_t n_common_81;
	uint32_t consecutive_pairs;
};

static void run_master(struct radiant_profile_fec_tx *tx, struct run_result *r)
{
	uint8_t body[8];
	uint8_t previous = 0u;

	memset(r, 0, sizeof(*r));

	for (uint32_t i = 0; i < RUN_MESSAGES; i++) {
		enum radiant_profile_slot_kind kind = radiant_profile_fec_tx_next(tx, body);

		zassert_not_equal(kind, RADIANT_PROFILE_SLOT_IDLE);
		r->page[i] = body[0];

		if (body[0] == RADIANT_PROFILE_COMMON_PAGE_80) {
			zassert_equal(kind, RADIANT_PROFILE_SLOT_COMMON_80);
			if (r->n_common_80 < ARRAY_SIZE(r->common_80_at)) {
				r->common_80_at[r->n_common_80] = i;
			}
			r->n_common_80++;
		} else if (body[0] == RADIANT_PROFILE_COMMON_PAGE_81) {
			zassert_equal(kind, RADIANT_PROFILE_SLOT_COMMON_81, NULL);
			r->n_common_81++;
			if (previous == RADIANT_PROFILE_COMMON_PAGE_80) {
				r->consecutive_pairs++;
			}
		}
		previous = body[0];
	}
}

/* The worst gap between successive occurrences of `page`, counting from before
 * the run started - so a page that never appears, or appears late, fails. */
static uint32_t worst_gap(const struct run_result *r, uint8_t page)
{
	uint32_t last = 0u;
	uint32_t worst = 0u;
	bool     seen = false;

	for (uint32_t i = 0; i < RUN_MESSAGES; i++) {
		if (r->page[i] != page) {
			continue;
		}
		if (seen && (i - last) > worst) {
			worst = i - last;
		}
		if (!seen && (i + 1u) > worst) {
			worst = i + 1u; /* how long the first one took */
		}
		seen = true;
		last = i;
	}
	return seen ? worst : RUN_MESSAGES;
}

static void init_master(struct radiant_profile_fec_tx *tx, bool metabolic)
{
	struct radiant_profile_fec_tx_cfg cfg;

	memset(&cfg, 0, sizeof(cfg));
	cfg.id.hw_revision = 1u;
	cfg.id.manufacturer_id = 255u; /* the ANT+ development id */
	cfg.id.model_number = 1u;
	cfg.id.sw_revision_main = 1u;
	cfg.id.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	cfg.id.serial_number = RADIANT_PROFILE_COMMON_INVALID_U32;
	cfg.equipment_type = RADIANT_PROFILE_FEC_TYPE_TREADMILL;
	cfg.caps.capabilities = RADIANT_PROFILE_FEC_CAP_SIMULATION;
	cfg.metabolic = metabolic;

	zassert_equal(radiant_profile_fec_tx_init(tx, &cfg), 0, NULL);
}

ZTEST(radiant_profile_fec_tx, test_interleave_meets_every_one_of_section_10_1s_rules)
{
	struct radiant_profile_fec_tx tx;
	struct run_result     r;

	init_master(&tx, false);
	run_master(&tx, &r);

	zassert_true(worst_gap(&r, RADIANT_PROFILE_FEC_PAGE_GENERAL) <= RADIANT_PROFILE_FEC_TX_MAX_GAP_16);
	zassert_true(worst_gap(&r, RADIANT_PROFILE_FEC_PAGE_TREADMILL) <= RADIANT_PROFILE_FEC_TX_MAX_GAP_19);
	zassert_true(worst_gap(&r, RADIANT_PROFILE_FEC_PAGE_SETTINGS) <= RADIANT_PROFILE_FEC_TX_MAX_GAP_SETTINGS);

	/* Page 16 twice consecutively, which is the other half of the first
	 * rule and the half a "once every 5th" implementation would miss. */
	{
		bool found_pair = false;

		for (uint32_t i = 1; i < RUN_MESSAGES; i++) {
			if (r.page[i] == RADIANT_PROFILE_FEC_PAGE_GENERAL &&
			    r.page[i - 1u] == RADIANT_PROFILE_FEC_PAGE_GENERAL) {
				found_pair = true;
				break;
			}
		}
		zassert_true(found_pair, NULL);
	}
}

ZTEST(radiant_profile_fec_tx, test_common_pages_are_consecutive_and_inside_66)
{
	struct radiant_profile_fec_tx tx;
	struct run_result     r;

	init_master(&tx, false);
	run_master(&tx, &r);

	zassert_true(r.n_common_80 >= 4u);
	zassert_equal(r.n_common_80, r.n_common_81);
	zassert_equal(r.consecutive_pairs, r.n_common_81);

	for (uint32_t i = 1; i < r.n_common_80 &&
			     i < ARRAY_SIZE(r.common_80_at); i++) {
		uint32_t gap = r.common_80_at[i] - r.common_80_at[i - 1u];

		zassert_equal(gap, RADIANT_PROFILE_FEC_TX_COMMON_INTERVAL, NULL);
		/* Pair due at least every 66 messages; radiant_profile_sched.c's 121 is wrong here. */
		zassert_true(gap <= 66u);
	}
}

ZTEST(radiant_profile_fec_tx, test_metabolic_page_shares_the_settings_budget)
{
	struct radiant_profile_fec_tx tx;
	struct run_result     r;

	init_master(&tx, true);
	run_master(&tx, &r);

	/* With page 18 enabled the two alternate in one slot, so each is due
	 * half as often - and both must still fit inside 20 messages. */
	zassert_true(worst_gap(&r, RADIANT_PROFILE_FEC_PAGE_SETTINGS) <=
			     RADIANT_PROFILE_FEC_TX_MAX_GAP_SETTINGS,
		     NULL);
	zassert_true(worst_gap(&r, RADIANT_PROFILE_FEC_PAGE_METABOLIC) <=
			     RADIANT_PROFILE_FEC_TX_MAX_GAP_SETTINGS,
		     NULL);

	/* And the two 5-message rules are unaffected by the extra page. */
	zassert_true(worst_gap(&r, RADIANT_PROFILE_FEC_PAGE_GENERAL) <=
			     RADIANT_PROFILE_FEC_TX_MAX_GAP_16, NULL);
	zassert_true(worst_gap(&r, RADIANT_PROFILE_FEC_PAGE_TREADMILL) <=
			     RADIANT_PROFILE_FEC_TX_MAX_GAP_19, NULL);
}

ZTEST(radiant_profile_fec_tx, test_command_status_preempts_without_breaking_the_rules)
{
	struct radiant_profile_fec_tx tx;
	struct run_result     r;
	uint8_t               echo[4] = { 0xFFu, 0x4Cu, 0x4Fu, 0xFFu };
	uint8_t               body[8];
	bool                  saw_status = false;

	init_master(&tx, false);

	/* A controller sending a track-resistance command every few messages,
	 * which is the worst realistic case for the interleave. */
	memset(&r, 0, sizeof(r));
	for (uint32_t i = 0; i < RUN_MESSAGES; i++) {
		if ((i % 17u) == 0u) {
			radiant_profile_fec_tx_command_answered(
				&tx, RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE,
				(uint8_t)i, RADIANT_PROFILE_FEC_CMD_STATUS_PASS, echo);
		}
		zassert_not_equal(radiant_profile_fec_tx_next(&tx, body),
				  RADIANT_PROFILE_SLOT_IDLE, NULL);
		r.page[i] = body[0];
		if (body[0] == RADIANT_PROFILE_FEC_PAGE_CMD_STATUS) {
			saw_status = true;
			zassert_equal(body[5], 0x4Cu, NULL);
			zassert_equal(body[6], 0x4Fu, NULL);
		}
	}

	zassert_true(saw_status);
	zassert_true(worst_gap(&r, RADIANT_PROFILE_FEC_PAGE_GENERAL) <= RADIANT_PROFILE_FEC_TX_MAX_GAP_16);
	zassert_true(worst_gap(&r, RADIANT_PROFILE_FEC_PAGE_TREADMILL) <= RADIANT_PROFILE_FEC_TX_MAX_GAP_19);
}

ZTEST(radiant_profile_fec_tx, test_on_request_delivers_page_54_and_refuses_the_rest)
{
	struct radiant_profile_fec_tx tx;
	uint8_t               body[8];
	uint32_t              seen = 0u;

	init_master(&tx, false);

	zassert_equal(radiant_profile_fec_tx_request(&tx, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES,
					     2u),
		      0, NULL);
	/* Pages already in the rotation are answered by waiting, and saying so
	 * lets the caller send the page 71 the document wants instead of
	 * silently scheduling a duplicate. */
	zassert_equal(radiant_profile_fec_tx_request(&tx, RADIANT_PROFILE_FEC_PAGE_TREADMILL,
					     1u),
		      -ENOTSUP, NULL);

	for (uint32_t i = 0; i < 40u; i++) {
		(void)radiant_profile_fec_tx_next(&tx, body);
		if (body[0] == RADIANT_PROFILE_FEC_PAGE_CAPABILITIES) {
			seen++;
			zassert_equal(body[7], RADIANT_PROFILE_FEC_CAP_SIMULATION, NULL);
		}
	}
	zassert_equal(seen, 2u);
}

/* ---------------------------------------------------------------------------
 * The golden vectors, which are the same bytes tools/vectors/treadmill-pages.antcap
 * holds and tools/test_compat_capture.py asserts from the Python side.
 * ---------------------------------------------------------------------------
 *
 * Every other case in this file proves the encoder agrees with the decoder
 * beside it, which is a claim about two functions written together. These are
 * hand computed from the scalings radiant_profile_fec_tx.h states, committed to a file,
 * and asserted from BOTH implementations - so a change that breaks one and not
 * the other is a disagreement between C and Python rather than a rewrite of
 * both at once.
 *
 * If these ever have to change, change the .antcap and the Python case in the
 * same commit and say in the message which reading of the document moved.
 */

static const uint8_t golden_page_16[8] = {
	0x10u, 0x13u, 0x28u, 0x64u, 0xB8u, 0x0Bu, 0x96u, 0x35u
};
static const uint8_t golden_page_17[8] = {
	0x11u, 0xFFu, 0xFFu, 0x78u, 0x2Cu, 0x01u, 0xFFu, 0x30u
};
static const uint8_t golden_page_19[8] = {
	0x13u, 0xFFu, 0xFFu, 0xFFu, 0x55u, 0x0Cu, 0x2Fu, 0x33u
};
static const uint8_t golden_page_54[8] = {
	0x36u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x04u
};
static const uint8_t golden_page_51[8] = {
	0x33u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x4Cu, 0x4Fu, 0xFFu
};
static const uint8_t golden_page_71[8] = {
	0x47u, 0x33u, 0x07u, 0x00u, 0xFFu, 0x4Cu, 0x4Fu, 0xFFu
};

ZTEST(radiant_profile_fec_tx, test_golden_vectors)
{
	struct radiant_profile_fec_general      g;
	struct radiant_profile_fec_settings     s;
	struct radiant_profile_fec_treadmill    t;
	struct radiant_profile_fec_capabilities c;
	struct radiant_profile_fec_cmd_status   st;
	uint8_t                         body[8];

	memset(&g, 0, sizeof(g));
	g.equipment_type = RADIANT_PROFILE_FEC_TYPE_TREADMILL;
	g.elapsed_time_qs = 40u;
	g.distance_m = 100u;
	g.distance_valid = true;
	g.speed_mm_s = 3000u;
	g.speed_valid = true;
	g.heart_rate_bpm = 150u;
	g.heart_rate_valid = true;
	g.hr_source = RADIANT_PROFILE_FEC_HR_SRC_ANTPLUS;
	g.state = RADIANT_PROFILE_FEC_STATE_IN_USE;
	zassert_equal(radiant_profile_fec_encode_general(&g, body), 0, NULL);
	zassert_mem_equal(body, golden_page_16, sizeof(body), NULL);

	memset(&s, 0, sizeof(s));
	s.cycle_length_cm = 120u;
	s.cycle_length_valid = true;
	s.incline_centi_pct = 300;
	s.incline_valid = true;
	s.resistance_valid = false;
	s.state = RADIANT_PROFILE_FEC_STATE_IN_USE;
	zassert_equal(radiant_profile_fec_encode_settings(&s, body), 0, NULL);
	zassert_mem_equal(body, golden_page_17, sizeof(body), NULL);

	memset(&t, 0, sizeof(t));
	t.cadence_strides_min = 85u;
	t.cadence_valid = true;
	t.neg_vertical_dm = 12u;
	t.pos_vertical_dm = 47u;
	t.capabilities = RADIANT_PROFILE_FEC_TREADMILL_CAP_NEG_VERTICAL |
			 RADIANT_PROFILE_FEC_TREADMILL_CAP_POS_VERTICAL;
	t.state = RADIANT_PROFILE_FEC_STATE_IN_USE;
	zassert_equal(radiant_profile_fec_encode_treadmill(&t, body), 0, NULL);
	zassert_mem_equal(body, golden_page_19, sizeof(body), NULL);

	memset(&c, 0, sizeof(c));
	c.capabilities = RADIANT_PROFILE_FEC_CAP_SIMULATION;
	c.max_resistance_valid = false;
	zassert_equal(radiant_profile_fec_encode_capabilities(&c, body), 0, NULL);
	zassert_mem_equal(body, golden_page_54, sizeof(body), NULL);

	memset(&st, 0, sizeof(st));
	st.last_command = RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE;
	st.sequence = 7u;
	st.status = RADIANT_PROFILE_FEC_CMD_STATUS_PASS;
	memcpy(st.data, &golden_page_51[4], sizeof(st.data));
	zassert_equal(radiant_profile_fec_encode_cmd_status(&st, body), 0, NULL);
	zassert_mem_equal(body, golden_page_71, sizeof(body), NULL);
}

ZTEST(radiant_profile_fec_tx, test_the_reported_incline_matches_the_commanded_grade)
{
	struct radiant_profile_fec_cmd_track_resistance cmd;
	struct radiant_profile_fec_settings             s;

	/*
	 * SS8.8.4: "If data page 17 is used by the controllable FE, the incline
	 * reported should match the grade received in this command page."
	 *
	 * Asserted from the WIRE BYTES of the two golden pages rather than from
	 * a variable that happens to hold both, because the two encodings are
	 * different - grade is an unsigned u16 biased by -200.00 %, incline is
	 * a plain sint16 - and a test that compared one variable to itself
	 * would pass with either encoding wrong.
	 */
	zassert_equal(radiant_profile_fec_decode_track_resistance(golden_page_51, &cmd),
		      0, NULL);
	zassert_equal(radiant_profile_fec_decode_settings(golden_page_17, &s), 0, NULL);

	zassert_true(cmd.grade_valid, NULL);
	zassert_true(s.incline_valid, NULL);
	zassert_equal(cmd.grade_centi_pct, s.incline_centi_pct);
	zassert_equal(cmd.grade_centi_pct, 300, NULL);

	/* And the bytes are NOT the same, which is the whole trap: 0x4F4C in
	 * the command against 0x012C in the report. */
	zassert_not_equal(golden_page_51[5], golden_page_17[4], NULL);
	zassert_not_equal(golden_page_51[6], golden_page_17[5], NULL);
}

/* ── The trainer half: page 25, pages 50/51 on request, page 55 in full ─── */

ZTEST(radiant_profile_fec_tx, test_trainer_page_round_trips_through_the_decoder)
{
	struct radiant_profile_fec_trainer in;
	struct radiant_profile_fec_trainer out;
	uint8_t                    body[8];

	memset(&in, 0, sizeof(in));
	in.event_count = 0xC3u;
	in.cadence_rpm = 90u;
	in.cadence_valid = true;
	in.acc_power_w = 0xBEEFu;
	in.inst_power_w = 0x5A7u; /* 1447 W: uses all twelve bits' high nibble */
	in.power_valid = true;
	in.trainer_status = RADIANT_PROFILE_FEC_TRAINER_STATUS_USER_CFG;
	in.flags = RADIANT_PROFILE_FEC_TARGET_POWER_SPEED_LOW;
	in.state = RADIANT_PROFILE_FEC_STATE_IN_USE;
	in.lap_toggle = true;

	zassert_equal(radiant_profile_fec_encode_trainer(&in, body), 0, NULL);
	zassert_equal(body[0], RADIANT_PROFILE_FEC_PAGE_TRAINER, NULL);
	zassert_equal(body[1], 0xC3u, NULL);
	zassert_equal(body[2], 90u, NULL);
	/* Accumulated power at bytes 3-4, NOT 4-5 as on Bicycle Power. */
	zassert_equal(body[3], 0xEFu, NULL);
	zassert_equal(body[4], 0xBEu, NULL);
	zassert_equal(body[5], 0xA7u, NULL);
	/* The power's high nibble low, the trainer status high. */
	zassert_equal(body[6], 0x45u, NULL);
	/* flags 1, state 3 with the lap toggle: 0xB1. */
	zassert_equal(body[7], 0xB1u, NULL);

	zassert_equal(radiant_profile_fec_decode_trainer(body, &out), 0, NULL);
	zassert_equal(out.event_count, in.event_count, NULL);
	zassert_equal(out.cadence_rpm, in.cadence_rpm, NULL);
	zassert_true(out.cadence_valid, NULL);
	zassert_equal(out.acc_power_w, in.acc_power_w, NULL);
	zassert_equal(out.inst_power_w, in.inst_power_w, NULL);
	zassert_true(out.power_valid, NULL);
	zassert_equal(out.trainer_status, in.trainer_status, NULL);
	zassert_equal(out.flags, in.flags, NULL);
	zassert_equal(out.state, RADIANT_PROFILE_FEC_STATE_IN_USE, NULL);
	zassert_true(out.lap_toggle, NULL);
}

ZTEST(radiant_profile_fec_tx, test_trainer_power_sentinel_and_its_neighbour)
{
	struct radiant_profile_fec_trainer in;
	struct radiant_profile_fec_trainer out;
	uint8_t                    body[8];

	memset(&in, 0, sizeof(in));
	in.trainer_status = 0x0Fu;
	in.cadence_valid = false;
	in.power_valid = false;
	in.inst_power_w = 200u; /* must not leak out under the sentinel */
	in.state = RADIANT_PROFILE_FEC_STATE_READY;

	zassert_equal(radiant_profile_fec_encode_trainer(&in, body), 0, NULL);
	zassert_equal(body[2], 0xFFu);
	zassert_equal(body[5], 0xFFu, NULL);
	zassert_equal(body[6] & 0x0Fu, 0x0Fu);
	zassert_equal(body[6] >> 4, 0x0Fu);
	zassert_equal(radiant_profile_fec_decode_trainer(body, &out), 0, NULL);
	zassert_false(out.power_valid, NULL);
	zassert_false(out.cadence_valid, NULL);

	/* A VALID 4095 W would be the sentinel and would condemn its own
	 * accumulator. It goes out as 4094. */
	in.power_valid = true;
	in.inst_power_w = 0x0FFFu;
	zassert_equal(radiant_profile_fec_encode_trainer(&in, body), 0, NULL);
	zassert_equal(radiant_profile_fec_decode_trainer(body, &out), 0, NULL);
	zassert_true(out.power_valid, NULL);
	zassert_equal(out.inst_power_w, 0x0FFEu, NULL);
}

static void init_trainer_master(struct radiant_profile_fec_tx *tx)
{
	struct radiant_profile_fec_tx_cfg cfg;

	memset(&cfg, 0, sizeof(cfg));
	cfg.id.hw_revision = 1u;
	cfg.id.manufacturer_id = 255u;
	cfg.id.model_number = 1u;
	cfg.id.sw_revision_main = 1u;
	cfg.id.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	cfg.id.serial_number = RADIANT_PROFILE_COMMON_INVALID_U32;
	cfg.equipment_type = RADIANT_PROFILE_FEC_TYPE_TRAINER;
	cfg.caps.capabilities = RADIANT_PROFILE_FEC_CAP_BASIC_RESISTANCE |
				RADIANT_PROFILE_FEC_CAP_TARGET_POWER |
				RADIANT_PROFILE_FEC_CAP_SIMULATION;
	cfg.caps.max_resistance_n = 2000u;
	cfg.caps.max_resistance_valid = true;
	cfg.metabolic = false;

	zassert_equal(radiant_profile_fec_tx_init(tx, &cfg), 0, NULL);
}

ZTEST(radiant_profile_fec_tx, test_trainer_schedule_sends_page_25_in_place_of_19)
{
	struct radiant_profile_fec_tx tx;
	struct run_result     r;
	bool                  found_pair = false;

	init_trainer_master(&tx);
	run_master(&tx, &r);

	/* SS10.1 with 25 where 19 was, and no 19 at all: a trainer sending a
	 * treadmill page would be decoded as one by any head unit. */
	zassert_equal(worst_gap(&r, RADIANT_PROFILE_FEC_PAGE_TREADMILL), RUN_MESSAGES);
	zassert_true(worst_gap(&r, RADIANT_PROFILE_FEC_PAGE_TRAINER) <= RADIANT_PROFILE_FEC_TX_MAX_GAP_19);
	zassert_true(worst_gap(&r, RADIANT_PROFILE_FEC_PAGE_GENERAL) <=
			     RADIANT_PROFILE_FEC_TX_MAX_GAP_16, NULL);
	zassert_true(worst_gap(&r, RADIANT_PROFILE_FEC_PAGE_SETTINGS) <= RADIANT_PROFILE_FEC_TX_MAX_GAP_SETTINGS);
	zassert_equal(worst_gap(&r, RADIANT_PROFILE_FEC_PAGE_METABOLIC), RUN_MESSAGES,
		      NULL);
	zassert_equal(r.consecutive_pairs, r.n_common_81, NULL);
	zassert_true(r.n_common_80 >= 4u, NULL);

	for (uint32_t i = 1; i < RUN_MESSAGES; i++) {
		if (r.page[i] == RADIANT_PROFILE_FEC_PAGE_GENERAL &&
		    r.page[i - 1u] == RADIANT_PROFILE_FEC_PAGE_GENERAL) {
			found_pair = true;
			break;
		}
	}
	zassert_true(found_pair, NULL);
}

ZTEST(radiant_profile_fec_tx, test_requests_for_17_50_51_are_served_and_others_refused)
{
	static const uint8_t pages[] = {
		RADIANT_PROFILE_FEC_PAGE_SETTINGS,
		RADIANT_PROFILE_FEC_PAGE_WIND_RESISTANCE,
		RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE,
	};
	struct radiant_profile_fec_tx                   tx;
	struct radiant_profile_fec_cmd_wind_resistance  w;
	struct radiant_profile_fec_cmd_track_resistance t;
	uint8_t                                 body[8];

	init_trainer_master(&tx);

	memset(&w, 0, sizeof(w));
	w.coefficient_centi = 51u;
	w.coefficient_valid = true;
	w.wind_speed_kph = -10;
	w.wind_speed_valid = true;
	w.drafting_centi = 100u;
	w.drafting_valid = true;
	radiant_profile_fec_tx_set_wind(&tx, &w);

	memset(&t, 0, sizeof(t));
	t.grade_centi_pct = 300;
	t.grade_valid = true;
	t.rolling_resistance = 80u; /* 0.004 in 5e-5 units */
	t.rolling_resistance_valid = true;
	radiant_profile_fec_tx_set_track(&tx, &t);

	for (size_t p = 0; p < ARRAY_SIZE(pages); p++) {
		uint32_t seen = 0u;

		zassert_equal(radiant_profile_fec_tx_request(&tx, pages[p], 1u), 0, "page %u", pages[p]);
		for (uint32_t i = 0; i < 20u; i++) {
			zassert_not_equal(radiant_profile_fec_tx_next(&tx, body),
					  RADIANT_PROFILE_SLOT_IDLE, NULL);
			if (body[0] != pages[p]) {
				continue;
			}
			/* Page 17 also rides the rotation; only the echo
			 * pages are counted exactly. */
			seen++;
			if (pages[p] == RADIANT_PROFILE_FEC_PAGE_WIND_RESISTANCE) {
				zassert_equal(body[5], 51u, NULL);
				zassert_equal(body[6], 117u);
				zassert_equal(body[7], 100u, NULL);
			} else if (pages[p] ==
				   RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE) {
				zassert_equal(body[5], 0x4Cu, NULL);
				zassert_equal(body[6], 0x4Fu, NULL);
				zassert_equal(body[7], 80u, NULL);
			}
		}
		if (pages[p] == RADIANT_PROFILE_FEC_PAGE_SETTINGS) {
			zassert_true(seen >= 1u, NULL);
		} else {
			zassert_equal(seen, 1u, "page %u", pages[p]);
		}
	}

	zassert_equal(radiant_profile_fec_tx_request(&tx, RADIANT_PROFILE_FEC_PAGE_TRAINER, 1u), -ENOTSUP);
	zassert_equal(radiant_profile_fec_tx_request(&tx, RADIANT_PROFILE_FEC_PAGE_GENERAL, 1u),
		      -ENOTSUP, NULL);
	/* A node that never called radiant_profile_fec_tx_set_user() (apps/trainer,
	 * apps/treadmill) has no page 55 to give: unchanged, -ENOTSUP. */
	zassert_equal(radiant_profile_fec_tx_request(&tx, RADIANT_PROFILE_FEC_PAGE_USER_CONFIG,
					     1u),
		      -ENOTSUP, NULL);
	zassert_equal(radiant_profile_fec_tx_request(&tx, 0x01u, 1u), -ENOTSUP);
}

ZTEST(radiant_profile_fec_tx, test_echo_pages_default_to_their_sentinels)
{
	struct radiant_profile_fec_tx tx;
	uint8_t               body[8];

	init_trainer_master(&tx);

	/* Nothing set yet: "use default" everywhere, never a zero grade
	 * (which is -200 %) or a zero drag coefficient. */
	zassert_equal(radiant_profile_fec_encode_wind_resistance(&tx.wind, body), 0, NULL);
	zassert_equal(body[5], 0xFFu, NULL);
	zassert_equal(body[6], 0xFFu, NULL);
	zassert_equal(body[7], 0xFFu, NULL);
	zassert_equal(radiant_profile_fec_encode_track_resistance(&tx.track, body), 0,
		      NULL);
	zassert_equal(body[5], 0xFFu, NULL);
	zassert_equal(body[6], 0xFFu, NULL);
	zassert_equal(body[7], 0xFFu, NULL);
}

ZTEST(radiant_profile_fec_tx, test_wind_and_track_encoders_invert_their_decoders)
{
	struct radiant_profile_fec_cmd_wind_resistance  w_in, w_out;
	struct radiant_profile_fec_cmd_track_resistance t_in, t_out;
	uint8_t                                 body[8];

	memset(&w_in, 0, sizeof(w_in));
	w_in.coefficient_centi = 40u;
	w_in.coefficient_valid = true;
	w_in.wind_speed_kph = 127;
	w_in.wind_speed_valid = true;
	w_in.drafting_valid = false;
	zassert_equal(radiant_profile_fec_encode_wind_resistance(&w_in, body), 0, NULL);
	zassert_equal(body[6], 254u);
	zassert_equal(radiant_profile_fec_decode_wind_resistance(body, &w_out), 0, NULL);
	zassert_equal(w_out.wind_speed_kph, 127, NULL);
	zassert_true(w_out.wind_speed_valid, NULL);
	zassert_false(w_out.drafting_valid, NULL);

	/* Clamped, not wrapped. */
	w_in.wind_speed_kph = 200;
	zassert_equal(radiant_profile_fec_encode_wind_resistance(&w_in, body), 0, NULL);
	zassert_equal(body[6], 254u, NULL);
	w_in.wind_speed_kph = -200;
	zassert_equal(radiant_profile_fec_encode_wind_resistance(&w_in, body), 0, NULL);
	zassert_equal(body[6], 0u, NULL);

	memset(&t_in, 0, sizeof(t_in));
	t_in.grade_centi_pct = -450;
	t_in.grade_valid = true;
	t_in.rolling_resistance_valid = false;
	zassert_equal(radiant_profile_fec_encode_track_resistance(&t_in, body), 0, NULL);
	zassert_equal(radiant_profile_fec_decode_track_resistance(body, &t_out), 0, NULL);
	zassert_true(t_out.grade_valid, NULL);
	zassert_equal(t_out.grade_centi_pct, -450, NULL);
	zassert_false(t_out.rolling_resistance_valid, NULL);
	t_in.grade_valid = false;
	zassert_equal(radiant_profile_fec_encode_track_resistance(&t_in, body), 0, NULL);
	zassert_equal(body[5], 0xFFu, NULL);
	zassert_equal(body[6], 0xFFu, NULL);
}

ZTEST(radiant_profile_fec_tx, test_user_config_packs_the_bicycle_fields)
{
	struct radiant_profile_fec_cmd_user_config in;
	struct radiant_profile_fec_cmd_user_config out;
	uint8_t                            body[8];

	memset(&in, 0, sizeof(in));
	in.user_weight_10g = 7500u;     /* 75.00 kg */
	in.user_weight_valid = true;
	in.bike_weight_50g = 200u;      /* 10.00 kg = 0x0C8 */
	in.bike_weight_valid = true;
	in.wheel_offset_mm = 3u;
	in.wheel_offset_valid = true;
	in.wheel_diameter_cm = 70u;     /* 0.70 m */
	in.wheel_diameter_valid = true;
	in.gear_ratio = 100u;           /* 3.00 */
	in.gear_ratio_valid = true;

	zassert_equal(radiant_profile_fec_encode_user_config(&in, body), 0, NULL);
	zassert_equal(body[0], RADIANT_PROFILE_FEC_PAGE_USER_CONFIG, NULL);
	zassert_equal(body[1], 0x4Cu, NULL); /* 7500 = 0x1D4C */
	zassert_equal(body[2], 0x1Du, NULL);
	zassert_equal(body[3], 0xFFu);
	/* 0x0C8: low nibble 8 into byte 4's HIGH nibble, beside offset 3. */
	zassert_equal(body[4], 0x83u, NULL);
	zassert_equal(body[5], 0x0Cu, NULL);
	zassert_equal(body[6], 70u, NULL);
	zassert_equal(body[7], 100u, NULL);

	zassert_equal(radiant_profile_fec_decode_user_config(body, &out), 0, NULL);
	zassert_equal(out.user_weight_10g, 7500u, NULL);
	zassert_true(out.user_weight_valid, NULL);
	zassert_equal(out.bike_weight_50g, 200u, NULL);
	zassert_true(out.bike_weight_valid, NULL);
	zassert_equal(out.wheel_offset_mm, 3u, NULL);
	zassert_true(out.wheel_offset_valid, NULL);
	zassert_equal(out.wheel_diameter_cm, 70u, NULL);
	zassert_true(out.wheel_diameter_valid, NULL);
	zassert_equal(out.gear_ratio, 100u, NULL);
	zassert_true(out.gear_ratio_valid, NULL);

	/* A weight using all twelve bits: 0xABC. */
	in.bike_weight_50g = 0xABCu;
	zassert_equal(radiant_profile_fec_encode_user_config(&in, body), 0, NULL);
	zassert_equal(body[4], 0xC3u, NULL);
	zassert_equal(body[5], 0xABu, NULL);
	zassert_equal(radiant_profile_fec_decode_user_config(body, &out), 0, NULL);
	zassert_equal(out.bike_weight_50g, 0xABCu, NULL);

	/* Too wide for the field, or equal to the sentinel while claiming to
	 * be valid: refused, never masked into a different number. */
	in.bike_weight_50g = 0x1000u;
	zassert_equal(radiant_profile_fec_encode_user_config(&in, body), -EINVAL, NULL);
	in.bike_weight_50g = 0x0FFFu;
	zassert_equal(radiant_profile_fec_encode_user_config(&in, body), -EINVAL, NULL);
	in.bike_weight_50g = 200u;
	in.wheel_offset_mm = 0x0Fu;
	zassert_equal(radiant_profile_fec_encode_user_config(&in, body), -EINVAL, NULL);
}

ZTEST(radiant_profile_fec_tx, test_user_config_sentinels_every_one)
{
	struct radiant_profile_fec_cmd_user_config in;
	struct radiant_profile_fec_cmd_user_config out;
	uint8_t                            body[8];

	memset(&in, 0, sizeof(in));
	zassert_equal(radiant_profile_fec_encode_user_config(&in, body), 0, NULL);
	zassert_equal(body[1], 0xFFu, NULL);
	zassert_equal(body[2], 0xFFu, NULL);
	zassert_equal(body[4], 0xFFu);
	zassert_equal(body[5], 0xFFu, NULL);
	zassert_equal(body[6], 0xFFu, NULL);
	/* The gear ratio's sentinel is zero, not 0xFF. */
	zassert_equal(body[7], 0x00u);

	zassert_equal(radiant_profile_fec_decode_user_config(body, &out), 0, NULL);
	zassert_false(out.user_weight_valid, NULL);
	zassert_false(out.bike_weight_valid, NULL);
	zassert_false(out.wheel_offset_valid, NULL);
	zassert_false(out.wheel_diameter_valid, NULL);
	zassert_false(out.gear_ratio_valid, NULL);

	/* And the trap the zero sentinel sets: 0xFF in byte 7 is a REAL gear
	 * ratio of 7.65. */
	body[7] = 0xFFu;
	zassert_equal(radiant_profile_fec_decode_user_config(body, &out), 0, NULL);
	zassert_true(out.gear_ratio_valid, NULL);
	zassert_equal(out.gear_ratio, 0xFFu, NULL);
}

ZTEST(radiant_profile_fec_tx, test_master_declines_null_arguments)
{
	struct radiant_profile_fec_tx tx;
	uint8_t               body[8];

	zassert_equal(radiant_profile_fec_tx_init(NULL, NULL), -EINVAL, NULL);
	init_master(&tx, false);
	zassert_equal(radiant_profile_fec_tx_next(NULL, body), RADIANT_PROFILE_SLOT_IDLE, NULL);
	zassert_equal(radiant_profile_fec_tx_next(&tx, NULL), RADIANT_PROFILE_SLOT_IDLE, NULL);
	zassert_equal(radiant_profile_fec_tx_messages(NULL), 0u, NULL);
}

/* -- Page 70 round trips: 55, 54 and 71 on request ------------------------ */

static void page70(uint8_t *body, uint8_t requested, uint8_t byte5, uint8_t type)
{
	body[0] = RADIANT_PROFILE_FEC_PAGE_REQUEST;
	body[1] = 0xFFu;
	body[2] = 0xFFu;
	body[3] = 0xFFu;
	body[4] = 0xFFu;
	body[5] = byte5;
	body[6] = requested;
	body[7] = type;
}

/* Run `n` messages and count those carrying `page`; the last copy is left in
 * `last`. */
static uint32_t count_page(struct radiant_profile_fec_tx *tx, uint8_t page,
			   uint32_t n, uint8_t *last)
{
	uint8_t  body[8];
	uint32_t seen = 0u;

	for (uint32_t i = 0; i < n; i++) {
		zassert_not_equal(radiant_profile_fec_tx_next(tx, body),
				  RADIANT_PROFILE_SLOT_IDLE, NULL);
		if (body[0] == page) {
			seen++;
			if (last != NULL) {
				memcpy(last, body, 8u);
			}
		}
	}
	return seen;
}

ZTEST(radiant_profile_fec_tx, test_page_55_is_served_on_request_with_the_config_in_use)
{
	struct radiant_profile_fec_tx              tx;
	struct radiant_profile_fec_cmd_user_config u;
	struct radiant_profile_fec_cmd_user_config back;
	uint8_t                                    req[8];
	uint8_t                                    got[8];

	init_trainer_master(&tx);

	/* Before radiant_profile_fec_tx_set_user(): not a page this node keeps. */
	page70(req, RADIANT_PROFILE_FEC_PAGE_USER_CONFIG, 1u,
	       RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE);
	zassert_equal(radiant_profile_fec_tx_handle_request(&tx, req), -ENOTSUP);
	zassert_equal(count_page(&tx, RADIANT_PROFILE_FEC_PAGE_USER_CONFIG, 20u, got), 0u);

	/* Set with every field invalid: each field's own sentinel, never a
	 * 0 kg rider. */
	memset(&u, 0, sizeof(u));
	radiant_profile_fec_tx_set_user(&tx, &u);
	zassert_equal(radiant_profile_fec_tx_handle_request(&tx, req), 0);
	zassert_equal(count_page(&tx, RADIANT_PROFILE_FEC_PAGE_USER_CONFIG, 20u, got), 1u);
	zassert_equal(got[1], 0xFFu);
	zassert_equal(got[2], 0xFFu);
	zassert_equal(got[4], 0xFFu);
	zassert_equal(got[5], 0xFFu);
	zassert_equal(got[6], 0xFFu);
	zassert_equal(got[7], 0x00u, "gear ratio sentinel is zero");

	memset(&u, 0, sizeof(u));
	u.user_weight_10g = 7550u; /* 75.50 kg */
	u.user_weight_valid = true;
	u.bike_weight_50g = 180u; /* 9.00 kg */
	u.bike_weight_valid = true;
	u.wheel_diameter_cm = 70u;
	u.wheel_diameter_valid = true;
	u.wheel_offset_mm = 2u;
	u.wheel_offset_valid = true;
	radiant_profile_fec_tx_set_user(&tx, &u);

	zassert_equal(radiant_profile_fec_tx_handle_request(&tx, req), 0);
	zassert_equal(count_page(&tx, RADIANT_PROFILE_FEC_PAGE_USER_CONFIG, 20u, got), 1u);
	zassert_equal(radiant_profile_fec_decode_user_config(got, &back), 0);
	zassert_equal(back.user_weight_10g, 7550u);
	zassert_equal(back.bike_weight_50g, 180u);
	zassert_equal(back.wheel_diameter_cm, 70u);
	zassert_equal(back.wheel_offset_mm, 2u);
	zassert_false(back.gear_ratio_valid);
}

ZTEST(radiant_profile_fec_tx, test_an_unrepresentable_user_config_cannot_wedge_the_master)
{
	struct radiant_profile_fec_tx              tx;
	struct radiant_profile_fec_cmd_user_config u;
	uint8_t                                    got[8];

	init_trainer_master(&tx);

	/* A bike weight AT the sentinel, flagged valid: the encoder refuses it,
	 * and a refused slot 3 would stop the group advancing. */
	memset(&u, 0, sizeof(u));
	u.bike_weight_50g = RADIANT_PROFILE_FEC_BIKE_WEIGHT_INVALID;
	u.bike_weight_valid = true;
	u.wheel_offset_mm = 0x20u;
	u.wheel_offset_valid = true;
	radiant_profile_fec_tx_set_user(&tx, &u);
	zassert_equal(radiant_profile_fec_tx_request(&tx, RADIANT_PROFILE_FEC_PAGE_USER_CONFIG,
						     1u), 0);
	zassert_equal(count_page(&tx, RADIANT_PROFILE_FEC_PAGE_USER_CONFIG, 20u, got), 1u);
	zassert_equal(got[4], 0xFFu, "offset and bike LSN both invalid");
	zassert_equal(got[5], 0xFFu);
	zassert_equal(radiant_profile_fec_tx_messages(&tx), 20u, "never stalled");
}

ZTEST(radiant_profile_fec_tx, test_page_70_ack_bit_is_answered_by_broadcast_count)
{
	struct radiant_profile_fec_tx tx;
	uint8_t                       req[8];

	init_trainer_master(&tx);

	/* Bit 7 + count 3: FE-C SS10.3 forbids the acknowledged reply, so the
	 * count is honoured and the copies go out as ordinary data slots. */
	page70(req, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 0x83u,
	       RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE);
	zassert_equal(radiant_profile_fec_tx_handle_request(&tx, req), 0);
	zassert_equal(count_page(&tx, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 60u, NULL), 3u);

	/* 0x80, "until a successful acknowledge": a bounded broadcast count. */
	page70(req, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 0x80u,
	       RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE);
	zassert_equal(radiant_profile_fec_tx_handle_request(&tx, req), 0);
	zassert_equal(count_page(&tx, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 80u, NULL),
		      RADIANT_PROFILE_FEC_TX_REQUEST_UNTIL_ACK_COUNT);

	/* Without bit 7 the count is the count. */
	page70(req, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 2u,
	       RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE);
	zassert_equal(radiant_profile_fec_tx_handle_request(&tx, req), 0);
	zassert_equal(count_page(&tx, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 60u, NULL), 2u);
}

ZTEST(radiant_profile_fec_tx, test_page_70_invalid_and_foreign_requests_schedule_nothing)
{
	struct radiant_profile_fec_tx tx;
	uint8_t                       req[8];

	init_trainer_master(&tx);

	/* 0x00 is reserved as invalid. */
	page70(req, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 0x00u,
	       RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE);
	zassert_equal(radiant_profile_fec_tx_handle_request(&tx, req), -EINVAL);
	/* Data page set, ANT-FS: not this master's to serve. */
	page70(req, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 1u,
	       RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE_SET);
	zassert_equal(radiant_profile_fec_tx_handle_request(&tx, req), -ENOTSUP);
	page70(req, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 1u,
	       RADIANT_PROFILE_FEC_REQUEST_CMD_ANTFS_SESSION);
	zassert_equal(radiant_profile_fec_tx_handle_request(&tx, req), -ENOTSUP);
	/* A page in the rotation. */
	page70(req, RADIANT_PROFILE_FEC_PAGE_TRAINER, 1u,
	       RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE);
	zassert_equal(radiant_profile_fec_tx_handle_request(&tx, req), -ENOTSUP);
	/* Not a page 70 at all. */
	req[0] = RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE;
	zassert_equal(radiant_profile_fec_tx_handle_request(&tx, req), -EINVAL);
	zassert_equal(radiant_profile_fec_tx_handle_request(NULL, req), -EINVAL);
	zassert_equal(radiant_profile_fec_tx_handle_request(&tx, NULL), -EINVAL);

	zassert_equal(count_page(&tx, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 40u, NULL), 0u);
	zassert_equal(count_page(&tx, RADIANT_PROFILE_FEC_PAGE_CMD_STATUS, 40u, NULL), 0u,
		      "no request is answered with a page 71");
}

ZTEST(radiant_profile_fec_tx, test_page_71_on_request_reports_the_command_not_the_request)
{
	struct radiant_profile_fec_tx         tx;
	struct radiant_profile_fec_cmd_status st;
	static const uint8_t                  echo[4] = { 0xFFu, 0x4Cu, 0x4Fu, 0x50u };
	uint8_t                               req[8];
	uint8_t                               got[8];

	init_trainer_master(&tx);

	/* Before any command: 255 / 255 / Uninitialised (SS8.12.3). */
	page70(req, RADIANT_PROFILE_FEC_PAGE_CMD_STATUS, 1u,
	       RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE);
	zassert_equal(radiant_profile_fec_tx_handle_request(&tx, req), 0);
	zassert_equal(count_page(&tx, RADIANT_PROFILE_FEC_PAGE_CMD_STATUS, 20u, got), 1u);
	zassert_equal(radiant_profile_fec_decode_cmd_status(got, &st), 0);
	zassert_equal(st.last_command, RADIANT_PROFILE_FEC_CMD_NONE);
	zassert_equal(st.sequence, RADIANT_PROFILE_FEC_CMD_NO_SEQ);
	zassert_equal(st.status, RADIANT_PROFILE_FEC_CMD_STATUS_UNINITIALISED);

	/* A page 51, answered; let its own page 71 go out. */
	radiant_profile_fec_tx_command_answered(&tx, RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE,
						0u, RADIANT_PROFILE_FEC_CMD_STATUS_PASS, echo);
	zassert_equal(count_page(&tx, RADIANT_PROFILE_FEC_PAGE_CMD_STATUS, 20u, NULL), 1u);

	/* Figure 6-2: the controller asks for page 71 to confirm the mode. The
	 * request must not become the "last command" it asks about. */
	page70(req, RADIANT_PROFILE_FEC_PAGE_CMD_STATUS, 2u,
	       RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE);
	zassert_equal(radiant_profile_fec_tx_handle_request(&tx, req), 0);
	zassert_equal(count_page(&tx, RADIANT_PROFILE_FEC_PAGE_CMD_STATUS, 40u, got), 2u);
	zassert_equal(radiant_profile_fec_decode_cmd_status(got, &st), 0);
	zassert_equal(st.last_command, RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE);
	zassert_equal(st.sequence, 0u);
	zassert_equal(st.status, RADIANT_PROFILE_FEC_CMD_STATUS_PASS);
	zassert_mem_equal(st.data, echo, 4u);
}

ZTEST(radiant_profile_fec_tx, test_page_54_on_request_carries_the_configured_capabilities)
{
	struct radiant_profile_fec_tx tx;
	uint8_t                       req[8];
	uint8_t                       got[8];

	init_trainer_master(&tx);
	page70(req, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 1u,
	       RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE);
	zassert_equal(radiant_profile_fec_tx_handle_request(&tx, req), 0);
	zassert_equal(count_page(&tx, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 20u, got), 1u);
	zassert_equal(got[5], 2000u & 0xFFu);
	zassert_equal(got[6], 2000u >> 8);
	zassert_equal(got[7], RADIANT_PROFILE_FEC_CAP_BASIC_RESISTANCE |
				      RADIANT_PROFILE_FEC_CAP_TARGET_POWER |
				      RADIANT_PROFILE_FEC_CAP_SIMULATION);
}

ZTEST(radiant_profile_fec_tx, test_slot3_alternates_pending_replies_across_common_pages)
{
	struct radiant_profile_fec_tx tx;
	uint8_t body[8];
	uint8_t request[8];
	unsigned int copies = 0u;

	init_trainer_master(&tx);
	/* The last two normal slot 3s before the common group are 53 and 58.
	 * Start with an initial tie at 53, then keep status pending. */
	for (unsigned int i = 0u; i < 53u; i++) {
		zassert_not_equal(radiant_profile_fec_tx_next(&tx, body),
				  RADIANT_PROFILE_SLOT_IDLE);
	}
	page70(request, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 3u,
	       RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE);
	zassert_equal(radiant_profile_fec_tx_handle_request(&tx, request), 0);

	for (unsigned int i = 53u; i <= 93u; i++) {
		static const uint8_t regular[] = { 16u, 16u, 25u, 25u, 17u };
		uint8_t expected = regular[i % ARRAY_SIZE(regular)];
		enum radiant_profile_slot_kind kind = RADIANT_PROFILE_SLOT_DATA;

		radiant_profile_fec_tx_command_answered(&tx,
			RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE, (uint8_t)i,
			RADIANT_PROFILE_FEC_CMD_STATUS_PASS, NULL);
		switch (i) {
		case 58u:
		case 73u:
		case 83u:
			expected = RADIANT_PROFILE_FEC_PAGE_CAPABILITIES;
			break;
		case 63u:
			expected = RADIANT_PROFILE_COMMON_PAGE_80;
			kind = RADIANT_PROFILE_SLOT_COMMON_80;
			break;
		case 64u:
			expected = RADIANT_PROFILE_COMMON_PAGE_81;
			kind = RADIANT_PROFILE_SLOT_COMMON_81;
			break;
		default:
			if (i % ARRAY_SIZE(regular) == 3u) {
				expected = RADIANT_PROFILE_FEC_PAGE_CMD_STATUS;
			}
			break;
		}
		zassert_equal(radiant_profile_fec_tx_next(&tx, body), kind, "message %u", i);
		zassert_equal(body[0], expected, "message %u", i);
		if (body[0] == RADIANT_PROFILE_FEC_PAGE_CAPABILITIES) {
			copies++;
		} else if (body[0] == RADIANT_PROFILE_FEC_PAGE_CMD_STATUS) {
			zassert_equal(body[2], i, "latest status at message %u", i);
		}
	}
	zassert_equal(copies, 3u);
}

/*
 * F2 across builds (docs/radiant-provenance-spec.md 12.3.11): a device with
 * provenance compiled in and no client attached transmits exactly what it
 * transmits with provenance compiled out. This case runs in radiant.unit
 * (CONFIG_RADIANT_SEC_PROVENANCE off) and in radiant.unit.provenance (on, no
 * client), and both must produce this one pinned digest of a 264-message
 * trace - trainer and treadmill-with-page-18 masters, page 71 every 17
 * messages, page 70 requests every 50 - so the two builds are compared by a
 * test rather than by two runs that each only agree with themselves.
 *
 * FNV-1a 32 over every message's slot kind and eight bytes. If an intended
 * change to the interleave moves it, re-pin it from the provenance-off
 * scenario and say so in the commit; the provenance scenario must then agree
 * without a change of its own.
 */
#define FEC_TRACE_DIGEST 0x3c7b63bdu

static uint32_t fnv1a(uint32_t h, const uint8_t *p, size_t n)
{
	for (size_t k = 0; k < n; k++) {
		h ^= p[k];
		h *= 16777619u;
	}
	return h;
}

static uint32_t trace_digest(struct radiant_profile_fec_tx *tx, uint32_t h)
{
	uint8_t echo[4] = { 0xFFu, 0x4Cu, 0x4Fu, 0xFFu };

	for (uint32_t i = 0; i < RUN_MESSAGES; i++) {
		uint8_t body[8];
		uint8_t kind;

		if ((i % 17u) == 0u) {
			radiant_profile_fec_tx_command_answered(
				tx, RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE,
				(uint8_t)i, RADIANT_PROFILE_FEC_CMD_STATUS_PASS, echo);
		}
		if ((i % 50u) == 7u) {
			zassert_equal(radiant_profile_fec_tx_request(
					      tx, RADIANT_PROFILE_FEC_PAGE_CAPABILITIES, 2u),
				      0);
		}
		kind = (uint8_t)radiant_profile_fec_tx_next(tx, body);
		zassert_not_equal(kind, (uint8_t)RADIANT_PROFILE_SLOT_IDLE);
		h = fnv1a(h, &kind, 1u);
		h = fnv1a(h, body, sizeof(body));
	}
	return h;
}

ZTEST(radiant_profile_fec_tx, test_the_264_message_trace_digest_is_the_same_in_every_build)
{
	struct radiant_profile_fec_tx tx;
	uint32_t              h = 2166136261u;

	init_trainer_master(&tx);
	h = trace_digest(&tx, h);
	init_master(&tx, true);
	h = trace_digest(&tx, h);

	TC_PRINT("FE-C trace digest 0x%08x (provenance %s)\n", h,
		 IS_ENABLED(CONFIG_RADIANT_SEC_PROVENANCE) ? "compiled in" : "compiled out");
	zassert_equal(h, FEC_TRACE_DIGEST, "digest 0x%08x", h);
}

ZTEST_SUITE(radiant_profile_fec_tx, NULL, NULL, NULL, NULL, NULL);
