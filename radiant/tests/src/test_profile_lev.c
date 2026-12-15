/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_profile_lev.c - ANT+ Light Electric Vehicle (0x14).
 *
 * Three suites:
 *   radiant_profile_lev       the page codecs, bit fields and Table 6-1;
 *   radiant_profile_lev_tx    the LEV (master): rotation, common cadence,
 *                             page 2 vs 34, requests, the receive side;
 *   radiant_profile_lev_disp  the display: the view and its transmit side.
 *
 * The golden vectors are shared byte for byte with tools/test_ant_pages.py
 * (TestLevPages). Change both or neither. Section and figure numbers are
 * those of the ANT+ LEV device profile, Rev 1.1.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_lev.h>
#include <radiant/radiant_profile_sched.h>

/* Golden vectors. Shared with tools/test_ant_pages.py. */
static const uint8_t vec_page1[8] = {0x01u, 0x3Cu, 0x11u, 0x0Au, 0xD6u, 0x00u, 0xFDu, 0xF0u};
static const uint8_t vec_page2[8] = {0x02u, 0x40u, 0xE2u, 0x01u, 0x2Du, 0xF0u, 0xFDu, 0xF0u};
static const uint8_t vec_page34[8] = {0x22u, 0x40u, 0xE2u, 0x01u, 0x7Du, 0xF0u, 0xFDu, 0xF0u};
static const uint8_t vec_page3[8] = {0x03u, 0x57u, 0x11u, 0x0Au, 0xD6u, 0x28u, 0xFDu, 0xF0u};
static const uint8_t vec_page4[8] = {0x04u, 0xFFu, 0x2Cu, 0x21u, 0x7Du, 0x92u, 0x0Bu, 0x02u};
static const uint8_t vec_page5[8] = {0x05u, 0xFFu, 0x22u, 0x30u, 0xF8u, 0xFFu, 0xFFu, 0xFFu};
static const uint8_t vec_page16[8] = {0x10u, 0x30u, 0xF8u, 0x18u, 0x19u, 0x01u, 0xFFu, 0x00u};
static const uint8_t vec_page70[8] = {0x46u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x02u, 0x04u, 0x01u};
/* Charging, walk assist inactive, -120 W, energy 0xFFF0. */
static const uint8_t vec_ebike[8] = {0xFBu, 0x52u, 0x01u, 0x07u, 0x88u, 0xFFu, 0xF0u, 0xFFu};

#define SPEED_253 253u /* 25.3 km/h */

static struct radiant_profile_lev_page1 golden_page1(void)
{
	return (struct radiant_profile_lev_page1){
		/* Motor warm (3), battery warm/hot (4) with its alert set. */
		.temperature = radiant_profile_lev_pack_temperature(false, 3u, true, 4u),
		.travel_mode = radiant_profile_lev_pack_travel_mode(2u, 1u),
		.system = RADIANT_PROFILE_LEV_SYS_LIGHT_ON | RADIANT_PROFILE_LEV_SYS_TURN_LEFT,
		.gear = radiant_profile_lev_pack_gear(true, true, 5u, 2u),
		.error = RADIANT_PROFILE_LEV_ERROR_NONE,
		.speed = SPEED_253,
	};
}

static struct radiant_profile_lev_page3 golden_page3(void)
{
	return (struct radiant_profile_lev_page3){
		.soc_pct = 87u,
		.battery_empty = false,
		.travel_mode = radiant_profile_lev_pack_travel_mode(2u, 1u),
		.system = RADIANT_PROFILE_LEV_SYS_LIGHT_ON | RADIANT_PROFILE_LEV_SYS_TURN_LEFT,
		.gear = radiant_profile_lev_pack_gear(true, true, 5u, 2u),
		.assist_pct = 40u,
		.speed = SPEED_253,
	};
}

static const struct radiant_profile_common_id lev_id = {
	.hw_revision = 1u,
	.manufacturer_id = 255u,
	.model_number = 0x1234u,
	.sw_revision_main = 7u,
	.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8,
	.serial_number = 0xDEADBEEFu,
};

static const struct radiant_profile_common_id disp_id = {
	.hw_revision = 2u,
	.manufacturer_id = 0x0102u,
	.model_number = 0x0304u,
	.sw_revision_main = 9u,
	.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8,
	.serial_number = 0x0A0B0C0Du,
};

/* ---------------------------------------------------------------------------
 * radiant_profile_lev: codecs
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_profile_lev, test_bit_fields)
{
	bool a, b;
	uint8_t x, y;
	uint16_t f;

	/* Table 5-3: motor in bits 7/6-4, battery in bits 3/2-0. */
	zassert_equal(radiant_profile_lev_pack_temperature(true, 5u, false, 1u), 0xD1u);
	radiant_profile_lev_unpack_temperature(0xD1u, &a, &x, &b, &y);
	zassert_true(a);
	zassert_equal(x, 5u);
	zassert_false(b);
	zassert_equal(y, 1u);

	/* Table 5-4: assist in bits 5-3, regen in 2-0, 7-6 reserved. */
	zassert_equal(radiant_profile_lev_pack_travel_mode(7u, 7u), 0x3Fu);
	radiant_profile_lev_unpack_travel_mode(0x1Au, &x, &y);
	zassert_equal(x, 3u);
	zassert_equal(y, 2u);

	/* Table 5-6: exist bit 7, manual bit 6, rear 5-2, front 1-0. */
	zassert_equal(radiant_profile_lev_pack_gear(true, false, 15u, 3u), 0xBFu);
	radiant_profile_lev_unpack_gear(0x46u, &a, &b, &x, &y);
	zassert_false(a);
	zassert_true(b);
	zassert_equal(x, 1u);
	zassert_equal(y, 2u);

	/* Table 5-15: rear 9-6, front 5-4, light 3, beam 2, left 1, right 0. */
	zassert_equal(radiant_profile_lev_pack_command(15u, 3u,
						       RADIANT_PROFILE_LEV_CMD_HIGH_BEAM),
		      0x03F4u);
	radiant_profile_lev_unpack_command(0x0119u, &x, &y, &f);
	zassert_equal(x, 4u);
	zassert_equal(y, 1u);
	zassert_equal(f, RADIANT_PROFILE_LEV_CMD_LIGHT_ON | RADIANT_PROFILE_LEV_CMD_TURN_RIGHT);

	/* Table 5-5 and Table 5-15 put the light bits in the same places. */
	zassert_equal(RADIANT_PROFILE_LEV_SYS_TURN_RIGHT, RADIANT_PROFILE_LEV_CMD_TURN_RIGHT);
	zassert_equal(RADIANT_PROFILE_LEV_SYS_TURN_LEFT, RADIANT_PROFILE_LEV_CMD_TURN_LEFT);
	zassert_equal(RADIANT_PROFILE_LEV_SYS_HIGH_BEAM, RADIANT_PROFILE_LEV_CMD_HIGH_BEAM);
	zassert_equal(RADIANT_PROFILE_LEV_SYS_LIGHT_ON, RADIANT_PROFILE_LEV_CMD_LIGHT_ON);
}

ZTEST(radiant_profile_lev, test_golden_vectors_round_trip)
{
	uint8_t out[8];
	struct radiant_profile_lev_page1 p1 = golden_page1(), d1;
	struct radiant_profile_lev_page2 p2 = {.odometer = 123456u, .range_km = 45u,
					       .speed = SPEED_253}, d2;
	struct radiant_profile_lev_page34 p34 = {.odometer = 123456u, .fuel = 125u,
						 .speed = SPEED_253}, d34;
	struct radiant_profile_lev_page3 p3 = golden_page3(), d3;
	/* 300 cycles, 63.7 Wh/km, 36.5 V, 52.3 km: byte [3] carries the high
	 * nibble of both 12-bit fields, fuel's (2) above the cycles' (1). */
	struct radiant_profile_lev_page4 p4 = {.charge_cycles = 300u, .fuel = 0x27Du,
					       .voltage_quarter = 146u,
					       .charge_distance = 523u}, d4;
	struct radiant_profile_lev_page5 p5 = {
		.modes_supported = radiant_profile_lev_pack_modes_supported(4u, 2u),
		.wheel_mm = 2096u}, d5;
	struct radiant_profile_lev_display p16 = {
		.wheel_mm = 2096u,
		.travel_mode = radiant_profile_lev_pack_travel_mode(3u, 0u),
		.command = radiant_profile_lev_pack_command(
			4u, 1u,
			RADIANT_PROFILE_LEV_CMD_LIGHT_ON | RADIANT_PROFILE_LEV_CMD_TURN_RIGHT),
		.manufacturer_id = 255u}, d16;
	struct radiant_profile_lev_request p70 = {.transmit_response = 2u, .page = 4u,
						  .command_type = 1u}, d70;

	zassert_ok(radiant_profile_lev_encode_page1(&p1, out));
	zassert_mem_equal(out, vec_page1, 8);
	zassert_ok(radiant_profile_lev_decode_page1(out, &d1));
	zassert_equal(d1.temperature, 0x3Cu);
	zassert_equal(d1.travel_mode, 0x11u);
	zassert_equal(d1.system, 0x0Au);
	zassert_equal(d1.gear, 0xD6u);
	zassert_equal(d1.error, 0u);
	zassert_equal(d1.speed, SPEED_253);

	zassert_ok(radiant_profile_lev_encode_page2(&p2, out));
	zassert_mem_equal(out, vec_page2, 8);
	zassert_ok(radiant_profile_lev_decode_page2(out, &d2));
	zassert_equal(d2.odometer, 123456u);
	zassert_equal(d2.range_km, 45u);
	zassert_equal(d2.speed, SPEED_253);

	zassert_ok(radiant_profile_lev_encode_page34(&p34, out));
	zassert_mem_equal(out, vec_page34, 8);
	zassert_ok(radiant_profile_lev_decode_page34(out, &d34));
	zassert_equal(d34.odometer, 123456u);
	zassert_equal(d34.fuel, 125u);
	zassert_equal(d34.speed, SPEED_253);

	zassert_ok(radiant_profile_lev_encode_page3(&p3, out));
	zassert_mem_equal(out, vec_page3, 8);
	zassert_ok(radiant_profile_lev_decode_page3(out, &d3));
	zassert_equal(d3.soc_pct, 87u);
	zassert_false(d3.battery_empty);
	zassert_equal(d3.travel_mode, p3.travel_mode);
	zassert_equal(d3.system, p3.system);
	zassert_equal(d3.gear, p3.gear);
	zassert_equal(d3.assist_pct, 40u);
	zassert_equal(d3.speed, SPEED_253);

	zassert_ok(radiant_profile_lev_encode_page4(&p4, out));
	zassert_mem_equal(out, vec_page4, 8);
	zassert_ok(radiant_profile_lev_decode_page4(out, &d4));
	zassert_equal(d4.charge_cycles, 300u);
	zassert_equal(d4.fuel, 0x27Du);
	zassert_equal(d4.voltage_quarter, 146u);
	zassert_equal(d4.charge_distance, 523u);

	zassert_ok(radiant_profile_lev_encode_page5(&p5, out));
	zassert_mem_equal(out, vec_page5, 8);
	zassert_ok(radiant_profile_lev_decode_page5(out, &d5));
	zassert_equal(d5.modes_supported, p5.modes_supported);
	zassert_equal(d5.wheel_mm, 2096u);

	zassert_ok(radiant_profile_lev_encode_display(&p16, out));
	zassert_mem_equal(out, vec_page16, 8);
	zassert_ok(radiant_profile_lev_decode_display(out, &d16));
	zassert_equal(d16.wheel_mm, 2096u);
	zassert_equal(d16.travel_mode, p16.travel_mode);
	zassert_equal(d16.command, p16.command);
	zassert_equal(d16.manufacturer_id, 255u);

	zassert_ok(radiant_profile_lev_encode_request(&p70, out));
	zassert_mem_equal(out, vec_page70, 8);
	zassert_ok(radiant_profile_lev_decode_request(out, &d70));
	zassert_equal(d70.transmit_response, 2u);
	zassert_equal(d70.page, 4u);
	zassert_equal(d70.command_type, 1u);
}

ZTEST(radiant_profile_lev, test_battery_empty_bit)
{
	struct radiant_profile_lev_page3 p = golden_page3(), d;
	uint8_t out[8];

	p.soc_pct = 2u;
	p.battery_empty = true;
	zassert_ok(radiant_profile_lev_encode_page3(&p, out));
	zassert_equal(out[1], 0x82u);
	zassert_ok(radiant_profile_lev_decode_page3(out, &d));
	zassert_true(d.battery_empty);
	zassert_equal(d.soc_pct, 2u);
}

ZTEST(radiant_profile_lev, test_maxima_and_sentinels)
{
	struct radiant_profile_lev_page2 p2 = {.odometer = RADIANT_PROFILE_LEV_ODOMETER_MAX,
					       .range_km = RADIANT_PROFILE_LEV_RANGE_MAX,
					       .speed = RADIANT_PROFILE_LEV_SPEED_MAX}, d2;
	struct radiant_profile_lev_display p16 = {
		.wheel_mm = RADIANT_PROFILE_LEV_WHEEL_NOT_SET,
		.travel_mode = RADIANT_PROFILE_LEV_TRAVEL_MODE_UNSET}, d16;
	struct radiant_profile_lev_page3 p3 = golden_page3();
	uint8_t out[8];

	zassert_ok(radiant_profile_lev_encode_page2(&p2, out));
	/* Reserved high nibbles stay 0xF even with every value bit set. */
	zassert_equal(out[5], 0xFFu);
	zassert_equal(out[7], 0xFFu);
	zassert_ok(radiant_profile_lev_decode_page2(out, &d2));
	zassert_equal(d2.odometer, 0xFFFFFFu);
	zassert_equal(d2.range_km, 4095u);
	zassert_equal(d2.speed, 4095u);

	/* Page 16's "not set" values for a display with no such setting. */
	zassert_ok(radiant_profile_lev_encode_display(&p16, out));
	zassert_equal(out[1], 0xFFu);
	zassert_equal(out[2], 0xFFu);
	zassert_equal(out[3], 0xFFu);
	zassert_ok(radiant_profile_lev_decode_display(out, &d16));
	zassert_equal(d16.wheel_mm, RADIANT_PROFILE_LEV_WHEEL_NOT_SET);

	/* % assist: 0..100 or 0xFF. */
	p3.assist_pct = RADIANT_PROFILE_LEV_ASSIST_PCT_UNKNOWN;
	zassert_ok(radiant_profile_lev_encode_page3(&p3, out));
	zassert_equal(out[5], 0xFFu);
}

/* Page 0xFB, RadiANT's provisional e-bike status. */
ZTEST(radiant_profile_lev, test_ebike_round_trip)
{
	const struct radiant_profile_lev_ebike e = {
		.charger = RADIANT_PROFILE_LEV_CHARGER_CHARGING,
		.walk_assist = RADIANT_PROFILE_LEV_WALK_INACTIVE,
		.motor_w = -120,
		.motor_energy = 0xFFF0u,
	};
	struct radiant_profile_lev_ebike edge = {
		.walk_assist = RADIANT_PROFILE_LEV_WALK_ACTIVE,
	}, d;
	const int16_t legal[] = {0, 1, -1, INT16_MAX, RADIANT_PROFILE_LEV_MOTOR_W_MIN,
				 RADIANT_PROFILE_LEV_MOTOR_W_UNKNOWN};
	uint8_t out[8];
	size_t i;

	zassert_ok(radiant_profile_lev_encode_ebike(&e, out));
	zassert_mem_equal(out, vec_ebike, 8);
	zassert_ok(radiant_profile_lev_decode_ebike(vec_ebike, &d));
	zassert_equal(d.charger, RADIANT_PROFILE_LEV_CHARGER_CHARGING);
	zassert_equal(d.walk_assist, RADIANT_PROFILE_LEV_WALK_INACTIVE);
	zassert_equal(d.motor_w, -120);
	zassert_equal(d.motor_energy, 0xFFF0u);

	for (i = 0u; i < ARRAY_SIZE(legal); i++) {
		edge.motor_w = legal[i];
		zassert_ok(radiant_profile_lev_encode_ebike(&edge, out));
		zassert_equal(out[3], 0x08u);
		zassert_ok(radiant_profile_lev_decode_ebike(out, &d));
		zassert_equal(d.motor_w, legal[i]);
		zassert_equal(d.walk_assist, RADIANT_PROFILE_LEV_WALK_ACTIVE);
	}
	edge.motor_w = RADIANT_PROFILE_LEV_MOTOR_W_UNKNOWN;
	zassert_ok(radiant_profile_lev_encode_ebike(&edge, out));
	zassert_equal(out[4], 0x00u);
	zassert_equal(out[5], 0x80u);
}

ZTEST(radiant_profile_lev, test_ebike_decoder_tolerance)
{
	const struct radiant_profile_lev_ebike untouched = {.charger = 2u, .motor_w = 77};
	struct radiant_profile_lev_ebike d = untouched;
	uint8_t body[8];

	/* Another manufacturer's 0xFB, or another version: not ours. */
	memcpy(body, vec_ebike, 8);
	body[1] = 0x53u;
	zassert_equal(radiant_profile_lev_decode_ebike(body, &d), -ENOTSUP);
	memcpy(body, vec_ebike, 8);
	body[2] = 2u;
	zassert_equal(radiant_profile_lev_decode_ebike(body, &d), -ENOTSUP);
	zassert_equal(d.charger, untouched.charger);
	zassert_equal(d.motor_w, untouched.motor_w);

	/* Reserved bits ignored, walk assist 3 read as unknown. */
	memcpy(body, vec_ebike, 8);
	body[3] = 0xFEu;
	zassert_ok(radiant_profile_lev_decode_ebike(body, &d));
	zassert_equal(d.charger, RADIANT_PROFILE_LEV_CHARGER_CONNECTED);
	zassert_equal(d.walk_assist, RADIANT_PROFILE_LEV_WALK_UNKNOWN);

	/* 0x8001 and 0x8002 are "no value" too, never -32767 W. */
	body[5] = 0x80u;
	body[4] = 0x01u;
	zassert_ok(radiant_profile_lev_decode_ebike(body, &d));
	zassert_equal(d.motor_w, RADIANT_PROFILE_LEV_MOTOR_W_UNKNOWN);
	body[4] = 0x02u;
	zassert_ok(radiant_profile_lev_decode_ebike(body, &d));
	zassert_equal(d.motor_w, RADIANT_PROFILE_LEV_MOTOR_W_UNKNOWN);
	body[4] = 0x03u;
	zassert_ok(radiant_profile_lev_decode_ebike(body, &d));
	zassert_equal(d.motor_w, RADIANT_PROFILE_LEV_MOTOR_W_MIN);
}

ZTEST(radiant_profile_lev, test_ebike_energy_delta_is_signed)
{
	zassert_equal(radiant_profile_lev_motor_energy_delta_j(75u, 0u), 750);
	zassert_equal(radiant_profile_lev_motor_energy_delta_j(0u, 25u), -250);
	/* Across the wrap, both ways. */
	zassert_equal(radiant_profile_lev_motor_energy_delta_j(100u, 65500u), 1360);
	zassert_equal(radiant_profile_lev_motor_energy_delta_j(65500u, 100u), -1360);
	zassert_equal(radiant_profile_lev_motor_energy_delta_j(0x7FFFu, 0u), 327670);
}

ZTEST(radiant_profile_lev, test_encoders_refuse_bad_fields)
{
	uint8_t out[8];
	struct radiant_profile_lev_page1 p1;
	struct radiant_profile_lev_page2 p2 = {0};
	struct radiant_profile_lev_page34 p34 = {0};
	struct radiant_profile_lev_page3 p3;
	struct radiant_profile_lev_page4 p4 = {0};
	struct radiant_profile_lev_page5 p5 = {0};
	struct radiant_profile_lev_display p16 = {0};
	struct radiant_profile_lev_request p70 = {0};

	p1 = golden_page1();
	p1.speed = 4096u;
	zassert_equal(radiant_profile_lev_encode_page1(&p1, out), -EINVAL);
	p1 = golden_page1();
	p1.travel_mode = 0x40u; /* reserved bit 6 */
	zassert_equal(radiant_profile_lev_encode_page1(&p1, out), -EINVAL);
	p1 = golden_page1();
	p1.system = 0x20u; /* reserved bit 5 */
	zassert_equal(radiant_profile_lev_encode_page1(&p1, out), -EINVAL);
	p1 = golden_page1();
	p1.temperature = radiant_profile_lev_pack_temperature(false, 6u, false, 0u);
	zassert_equal(radiant_profile_lev_encode_page1(&p1, out), -EINVAL);
	p1.temperature = radiant_profile_lev_pack_temperature(false, 0u, false, 7u);
	zassert_equal(radiant_profile_lev_encode_page1(&p1, out), -EINVAL);
	zassert_equal(radiant_profile_lev_encode_page1(NULL, out), -EINVAL);
	zassert_equal(radiant_profile_lev_encode_page1(&p1, NULL), -EINVAL);

	p2.odometer = 0x1000000u;
	zassert_equal(radiant_profile_lev_encode_page2(&p2, out), -EINVAL);
	p2.odometer = 0u;
	p2.range_km = 4096u;
	zassert_equal(radiant_profile_lev_encode_page2(&p2, out), -EINVAL);

	p34.fuel = 4096u;
	zassert_equal(radiant_profile_lev_encode_page34(&p34, out), -EINVAL);

	p3 = golden_page3();
	p3.soc_pct = 101u;
	zassert_equal(radiant_profile_lev_encode_page3(&p3, out), -EINVAL);
	p3 = golden_page3();
	p3.assist_pct = 101u;
	zassert_equal(radiant_profile_lev_encode_page3(&p3, out), -EINVAL);
	p3 = golden_page3();
	p3.travel_mode = 0x80u;
	zassert_equal(radiant_profile_lev_encode_page3(&p3, out), -EINVAL);

	p4.charge_cycles = 4096u;
	zassert_equal(radiant_profile_lev_encode_page4(&p4, out), -EINVAL);
	p4.charge_cycles = 0u;
	p4.fuel = 4096u;
	zassert_equal(radiant_profile_lev_encode_page4(&p4, out), -EINVAL);

	p5.wheel_mm = 4096u;
	zassert_equal(radiant_profile_lev_encode_page5(&p5, out), -EINVAL);
	p5.wheel_mm = 0u;
	p5.modes_supported = 0xC0u;
	zassert_equal(radiant_profile_lev_encode_page5(&p5, out), -EINVAL);

	p16.wheel_mm = 4096u;
	zassert_equal(radiant_profile_lev_encode_display(&p16, out), -EINVAL);
	p16.wheel_mm = 0u;
	p16.travel_mode = 0x40u; /* neither 0xFF nor a valid Table 5-4 byte */
	zassert_equal(radiant_profile_lev_encode_display(&p16, out), -EINVAL);
	p16.travel_mode = 0u;
	p16.command = 0x0400u; /* reserved bit 10 */
	zassert_equal(radiant_profile_lev_encode_display(&p16, out), -EINVAL);

	/* 0x00 is page 70's invalid transmission response. */
	zassert_equal(radiant_profile_lev_encode_request(&p70, out), -EINVAL);
}

ZTEST(radiant_profile_lev, test_ebike_encoder_refuses)
{
	struct radiant_profile_lev_ebike e = {0};
	uint8_t out[8];

	e.charger = 4u;
	zassert_equal(radiant_profile_lev_encode_ebike(&e, out), -EINVAL);
	e.charger = 0u;
	e.walk_assist = 3u;
	zassert_equal(radiant_profile_lev_encode_ebike(&e, out), -EINVAL);
	e.walk_assist = 0u;
	e.motor_w = -32767; /* 0x8001 */
	zassert_equal(radiant_profile_lev_encode_ebike(&e, out), -EINVAL);
	e.motor_w = -32766; /* 0x8002 */
	zassert_equal(radiant_profile_lev_encode_ebike(&e, out), -EINVAL);
	zassert_equal(radiant_profile_lev_encode_ebike(NULL, out), -EINVAL);
	zassert_equal(radiant_profile_lev_encode_ebike(&e, NULL), -EINVAL);
}

ZTEST(radiant_profile_lev, test_decoders_check_page_number)
{
	struct radiant_profile_lev_page1 p1;
	struct radiant_profile_lev_page2 p2;
	struct radiant_profile_lev_page34 p34;
	struct radiant_profile_lev_page3 p3;
	struct radiant_profile_lev_page4 p4;
	struct radiant_profile_lev_page5 p5;
	struct radiant_profile_lev_display p16;
	struct radiant_profile_lev_request p70;
	struct radiant_profile_lev_ebike eb;

	zassert_equal(radiant_profile_lev_decode_ebike(vec_page1, &eb), -EINVAL);
	zassert_equal(radiant_profile_lev_decode_page1(vec_page2, &p1), -EINVAL);
	zassert_equal(radiant_profile_lev_decode_page2(vec_page34, &p2), -EINVAL);
	zassert_equal(radiant_profile_lev_decode_page34(vec_page2, &p34), -EINVAL);
	zassert_equal(radiant_profile_lev_decode_page3(vec_page1, &p3), -EINVAL);
	zassert_equal(radiant_profile_lev_decode_page4(vec_page5, &p4), -EINVAL);
	zassert_equal(radiant_profile_lev_decode_page5(vec_page4, &p5), -EINVAL);
	zassert_equal(radiant_profile_lev_decode_display(vec_page70, &p16), -EINVAL);
	zassert_equal(radiant_profile_lev_decode_request(vec_page16, &p70), -EINVAL);
	zassert_equal(radiant_profile_lev_decode_page1(NULL, &p1), -EINVAL);
}

/* Table 6-1, both columns, every row. */
ZTEST(radiant_profile_lev, test_travel_mode_table_6_1)
{
	static const uint8_t settings[7][7] = {
		{7},
		{3, 7},
		{2, 4, 7},
		{1, 3, 5, 7},
		{1, 2, 3, 5, 7},
		{1, 2, 3, 4, 5, 7},
		{1, 2, 3, 4, 5, 6, 7},
	};
	/* The groupings column: index of the group each mode 1..7 falls in. */
	static const uint8_t groups[7][7] = {
		{0, 0, 0, 0, 0, 0, 0},
		{0, 0, 0, 1, 1, 1, 1},
		{0, 0, 1, 1, 2, 2, 2},
		{0, 1, 1, 2, 2, 3, 3},
		{0, 1, 2, 3, 3, 4, 4},
		{0, 1, 2, 3, 4, 5, 5},
		{0, 1, 2, 3, 4, 5, 6},
	};
	uint8_t n, i, m, got;

	for (n = 1u; n <= 7u; n++) {
		for (i = 0u; i < n; i++) {
			zassert_ok(radiant_profile_lev_mode_setting(n, i, &got));
			zassert_equal(got, settings[n - 1u][i], "n=%u i=%u", (unsigned int)n, (unsigned int)i);
		}
		zassert_equal(radiant_profile_lev_mode_setting(n, n, &got), -EINVAL);
		for (m = 1u; m <= 7u; m++) {
			zassert_ok(radiant_profile_lev_mode_group(n, m, &got));
			zassert_equal(got, groups[n - 1u][m - 1u], "n=%u m=%u", (unsigned int)n, (unsigned int)m);
		}
	}

	/* Section 6.1.2: a two-mode display reads an LEV's mode 2 as "low". */
	zassert_ok(radiant_profile_lev_mode_group(2u, 2u, &got));
	zassert_equal(got, 0u);
	/* Section 6.1.1: a 3-mode LEV is driven with 2, 4, 7 only. */
	zassert_ok(radiant_profile_lev_mode_setting(3u, 1u, &got));
	zassert_equal(got, 4u);

	zassert_equal(radiant_profile_lev_mode_setting(0u, 0u, &got), -EINVAL);
	zassert_equal(radiant_profile_lev_mode_setting(8u, 0u, &got), -EINVAL);
	zassert_equal(radiant_profile_lev_mode_group(3u, 0u, &got), -EINVAL); /* off */
	zassert_equal(radiant_profile_lev_mode_group(3u, 8u, &got), -EINVAL);
}

/* ---------------------------------------------------------------------------
 * radiant_profile_lev_tx: the LEV
 * ---------------------------------------------------------------------------
 */

#define RUN_MAX 600u

static struct radiant_profile_lev lev;
static uint8_t sent[RUN_MAX];
static enum radiant_profile_slot_kind kinds[RUN_MAX];

static void lev_setup_cfg(bool use_page_34, bool send_page_4, bool send_ebike)
{
	const struct radiant_profile_lev_cfg cfg = {
		.id = lev_id,
		.use_page_34 = use_page_34,
		.send_page_4 = send_page_4,
		.send_ebike = send_ebike,
	};
	struct radiant_profile_lev_page1 p1 = golden_page1();
	struct radiant_profile_lev_page3 p3 = golden_page3();

	zassert_ok(radiant_profile_lev_init(&lev, &cfg));
	radiant_profile_lev_set_page1(&lev, &p1);
	radiant_profile_lev_set_page3(&lev, &p3);
}

static void lev_setup(bool use_page_34, bool send_page_4)
{
	lev_setup_cfg(use_page_34, send_page_4, false);
}

/* Run n messages into sent[from..]. */
static void lev_run(uint32_t from, uint32_t n)
{
	uint8_t body[8];
	uint32_t i;

	for (i = from; i < from + n; i++) {
		kinds[i] = radiant_profile_lev_next(&lev, body);
		zassert_not_equal(kinds[i], RADIANT_PROFILE_SLOT_IDLE, "idle at %u", (unsigned int)i);
		sent[i] = body[0];
	}
}

static bool is_common(uint8_t page)
{
	return page == RADIANT_PROFILE_COMMON_PAGE_80 || page == RADIANT_PROFILE_COMMON_PAGE_81;
}

ZTEST(radiant_profile_lev_tx, test_rotation_and_common_every_20th)
{
	uint32_t i, last = 0u, commons = 0u;

	lev_setup(false, false);
	lev_run(0u, RUN_MAX);

	/* Figure 5-2: 1 2 3 X ... 1 2 3 80 1 2 3 X ... 1 2 3 81. */
	for (i = 0u; i < RUN_MAX; i++) {
		switch (i % 4u) {
		case 0:
			zassert_equal(sent[i], 0x01u, "at %u", (unsigned int)i);
			break;
		case 1:
			zassert_equal(sent[i], 0x02u, "at %u", (unsigned int)i);
			break;
		case 2:
			zassert_equal(sent[i], 0x03u, "at %u", (unsigned int)i);
			break;
		default:
			zassert_true(sent[i] == 0x05u || is_common(sent[i]), "at %u", (unsigned int)i);
			break;
		}
		if (is_common(sent[i])) {
			/* The 20th channel period: 19 other pages between. */
			zassert_equal(i - last, commons == 0u ? 19u : 20u, "common at %u", (unsigned int)i);
			zassert_equal(sent[i], (commons % 2u == 0u)
						       ? RADIANT_PROFILE_COMMON_PAGE_80
						       : RADIANT_PROFILE_COMMON_PAGE_81);
			zassert_equal(kinds[i], (commons % 2u == 0u)
							? RADIANT_PROFILE_SLOT_COMMON_80
							: RADIANT_PROFILE_SLOT_COMMON_81);
			last = i;
			commons++;
		} else {
			zassert_equal(kinds[i], RADIANT_PROFILE_SLOT_DATA);
		}
	}
	/* Each of 80 and 81 every 40th message, Table 7-1. */
	zassert_equal(commons, RUN_MAX / 20u);
}

ZTEST(radiant_profile_lev_tx, test_fourth_slot_alternates_4_and_5)
{
	uint32_t i;
	uint8_t prev = 0u;

	lev_setup(false, true);
	lev_run(0u, 200u);

	for (i = 3u; i < 200u; i += 4u) {
		if (is_common(sent[i])) {
			continue; /* the common page does not take a turn */
		}
		zassert_true(sent[i] == 0x04u || sent[i] == 0x05u);
		zassert_not_equal(sent[i], prev, "fourth slot repeated at %u", (unsigned int)i);
		prev = sent[i];
	}
}

/* Page 0xFB takes every second fourth slot the common page leaves: 2 in 20
 * channel periods, 8 and 12 apart. Pages 1 to 3 and the common pages keep
 * exactly the places they have without it. */
ZTEST(radiant_profile_lev_tx, test_ebike_shares_the_fourth_slot)
{
	static uint8_t plain[200];
	uint32_t i, p4, count[256];
	int pass;

	for (pass = 0; pass < 2; pass++) {
		const bool page_4 = pass == 1;

		lev_setup(false, page_4);
		lev_run(0u, 200u);
		memcpy(plain, sent, sizeof(plain));

		lev_setup_cfg(false, page_4, true);
		lev_run(0u, 200u);
		memset(count, 0, sizeof(count));
		for (i = 0u; i < 200u; i++) {
			count[sent[i]]++;
			if (i % 4u != 3u || is_common(plain[i])) {
				zassert_equal(sent[i], plain[i], "at %u", (unsigned int)i);
			}
		}
		p4 = page_4 ? 10u : 0u;
		zassert_equal(count[0xFB], 20u);
		zassert_equal(count[0x04], p4);
		zassert_equal(count[0x05], 20u - p4);
		for (i = 0u; i < 200u; i += 20u) {
			zassert_equal(sent[i + 7u], 0xFBu, "at %u", (unsigned int)i);
			zassert_equal(sent[i + 15u], 0xFBu, "at %u", (unsigned int)i);
		}
	}
}

/* A value the encoder would refuse must not reach the rotation: the first
 * 0xFB slot would then stall it, and pages 1 to 3 and 80/81 with it. */
ZTEST(radiant_profile_lev_tx, test_bad_ebike_value_does_not_stop_the_rotation)
{
	struct radiant_profile_lev_ebike e = {
		.charger = RADIANT_PROFILE_LEV_CHARGER_CHARGING,
		.motor_w = 200,
		.motor_energy = 5u,
	};
	uint8_t body[8];

	lev_setup_cfg(false, true, true);
	zassert_ok(radiant_profile_lev_set_ebike(&lev, &e));
	e.motor_w = 300;
	e.charger = 4u;
	zassert_equal(radiant_profile_lev_set_ebike(&lev, &e), -EINVAL);
	e.charger = 0u;
	e.motor_w = -32767;
	zassert_equal(radiant_profile_lev_set_ebike(&lev, &e), -EINVAL);
	zassert_equal(radiant_profile_lev_set_ebike(&lev, NULL), -EINVAL);
	zassert_equal(radiant_profile_lev_set_ebike(NULL, &e), -EINVAL);

	lev_run(0u, 40u); /* asserts that no message is idle */
	zassert_equal(sent[19], RADIANT_PROFILE_COMMON_PAGE_80);
	zassert_equal(sent[39], RADIANT_PROFILE_COMMON_PAGE_81);

	/* The last good value is what goes out. */
	zassert_ok(radiant_profile_lev_request(&lev, 0xFBu, 1u));
	(void)radiant_profile_lev_next(&lev, body);
	zassert_equal(body[0], 0xFBu);
	zassert_equal(body[3], RADIANT_PROFILE_LEV_CHARGER_CHARGING);
	zassert_equal(body[4], 200u);
	zassert_equal(body[6], 5u);
}

ZTEST(radiant_profile_lev_tx, test_ebike_request)
{
	uint8_t body[8];

	/* A LEV that does not send the page does not answer for it. */
	lev_setup(false, false);
	zassert_equal(radiant_profile_lev_request(&lev, 0xFBu, 1u), -ENOTSUP);

	/* One that does, and was never given a value, claims none. */
	lev_setup_cfg(false, false, true);
	zassert_ok(radiant_profile_lev_request(&lev, 0xFBu, 1u));
	zassert_equal(radiant_profile_lev_next(&lev, body), RADIANT_PROFILE_SLOT_DATA);
	zassert_equal(body[0], 0xFBu);
	zassert_equal(body[3], 0u);
	zassert_equal(body[4], 0x00u);
	zassert_equal(body[5], 0x80u);
	zassert_equal(radiant_profile_lev_next(&lev, body), RADIANT_PROFILE_SLOT_DATA);
	zassert_equal(body[0], 0x01u);
}

ZTEST(radiant_profile_lev_tx, test_page_34_with_page_2_every_120)
{
	uint32_t i, last2 = 0u, n2 = 0u, n34 = 0u;
	struct radiant_profile_lev_page2 p2 = {.odometer = 1u, .range_km = 2u, .speed = 3u};
	struct radiant_profile_lev_page34 p34 = {.odometer = 1u, .fuel = 2u, .speed = 3u};

	lev_setup(true, false);
	radiant_profile_lev_set_page2(&lev, &p2);
	radiant_profile_lev_set_page34(&lev, &p34);
	lev_run(0u, RUN_MAX);

	/* The first slot 1 is page 2: a page-2-only display gets the range at
	 * once rather than after 30 s. */
	zassert_equal(sent[1], 0x02u);
	for (i = 0u; i < RUN_MAX; i++) {
		if (sent[i] == 0x02u) {
			if (n2 != 0u) {
				/* Never more than 120 messages apart (30 s),
				 * and no sooner than needed either. */
				zassert_equal(i - last2, RADIANT_PROFILE_LEV_PAGE_2_EVERY,
					      "page 2 gap %u at %u", (unsigned int)(i - last2), (unsigned int)i);
			}
			last2 = i;
			n2++;
		} else if (sent[i] == 0x22u) {
			zassert_equal(i % 4u, 1u);
			n34++;
		}
	}
	zassert_true(n2 >= 5u);
	zassert_true(n34 > 20u * n2);
}

/* Figure 5-3: a request after page 1 is answered on the next period, the
 * rotation restarts at page 1, and the next common page comes 22 periods
 * after the last one. */
ZTEST(radiant_profile_lev_tx, test_request_figure_5_3)
{
	struct radiant_profile_lev_page4 p4 = {.charge_cycles = 7u};

	lev_setup(false, false);
	radiant_profile_lev_set_page4(&lev, &p4);

	lev_run(0u, 37u); /* 80 at 19, then up to page 1 at 36 */
	zassert_equal(sent[19], RADIANT_PROFILE_COMMON_PAGE_80);
	zassert_equal(sent[36], 0x01u);

	zassert_ok(radiant_profile_lev_request(&lev, 0x04u, 1u));
	lev_run(37u, 10u);
	zassert_equal(sent[37], 0x04u, "Y on the next channel period");
	zassert_equal(kinds[37], RADIANT_PROFILE_SLOT_DATA);
	zassert_equal(sent[38], 0x01u, "rotation restarted");
	zassert_equal(sent[39], 0x02u);
	zassert_equal(sent[40], 0x03u);
	zassert_equal(sent[41], RADIANT_PROFILE_COMMON_PAGE_81);
	zassert_equal(41u - 19u, 22u);
}

ZTEST(radiant_profile_lev_tx, test_request_counts_and_limits)
{
	uint8_t body[8];
	const uint8_t ack_until[8] = {0x46u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x80u, 0x05u, 0x01u};
	const uint8_t antfs[8] = {0x46u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x01u, 0x05u, 0x02u};
	uint32_t i;

	lev_setup(false, true);

	/* Clamped to 4: one second's worth (section 5.11.2.2). */
	zassert_ok(radiant_profile_lev_request(&lev, 0x05u, 9u));
	lev_run(0u, 6u);
	for (i = 0u; i < 4u; i++) {
		zassert_equal(sent[i], 0x05u);
	}
	zassert_equal(sent[4], 0x01u);
	zassert_equal(sent[5], 0x02u);

	/* Through page 70: count 2, then the rotation. */
	zassert_ok(radiant_profile_lev_apply_request(&lev, vec_page70));
	lev_run(6u, 3u);
	zassert_equal(sent[6], 0x04u);
	zassert_equal(sent[7], 0x04u);
	zassert_equal(sent[8], 0x01u);

	/* "Until acknowledged" carries count 0; a broadcaster sends it once. */
	zassert_ok(radiant_profile_lev_apply_request(&lev, ack_until));
	zassert_equal(radiant_profile_lev_next(&lev, body), RADIANT_PROFILE_SLOT_DATA);
	zassert_equal(body[0], 0x05u);
	zassert_equal(radiant_profile_lev_next(&lev, body), RADIANT_PROFILE_SLOT_DATA);
	zassert_equal(body[0], 0x01u);

	/* Pages the LEV does not send may go unanswered (section 5.11.2). */
	zassert_equal(radiant_profile_lev_request(&lev, 0x10u, 1u), -ENOTSUP);
	zassert_equal(radiant_profile_lev_request(&lev, 0x52u, 1u), -ENOTSUP);
	zassert_equal(radiant_profile_lev_apply_request(&lev, antfs), -EINVAL);
	zassert_equal(radiant_profile_lev_rx(&lev, antfs, NULL), -ENOTSUP);
}

/* A request pending when the common page is due delays the common page:
 * the reply goes on the next channel period whatever that slot was. */
ZTEST(radiant_profile_lev_tx, test_request_preempts_due_common)
{
	lev_setup(false, false);
	lev_run(0u, 19u); /* up to page 3 at 18; 19 is the common slot */
	zassert_ok(radiant_profile_lev_request(&lev, 0x05u, 1u));
	lev_run(19u, 8u);
	zassert_equal(sent[19], 0x05u);
	zassert_equal(sent[20], 0x01u);
	zassert_equal(sent[21], 0x02u);
	zassert_equal(sent[22], 0x03u);
	zassert_equal(sent[23], RADIANT_PROFILE_COMMON_PAGE_80);
}

/* Page 16 is unauthenticated, so receiving it leaves page 5 alone: the
 * application accepts the circumference with set_page5() or does not. */
ZTEST(radiant_profile_lev_tx, test_rx_page_16_leaves_page5_alone)
{
	uint8_t body[8];
	struct radiant_profile_lev_display d;
	struct radiant_profile_lev_page5 p5 = {.wheel_mm = 1500u}, got;
	uint8_t unset[8];
	const struct radiant_profile_lev_display not_set = {
		.wheel_mm = RADIANT_PROFILE_LEV_WHEEL_NOT_SET,
		.travel_mode = RADIANT_PROFILE_LEV_TRAVEL_MODE_UNSET,
		.command = RADIANT_PROFILE_LEV_CMD_HIGH_BEAM,
	};

	lev_setup(false, false);
	radiant_profile_lev_set_page5(&lev, &p5);

	zassert_equal(radiant_profile_lev_rx(&lev, vec_page16, &d),
		      (int)RADIANT_PROFILE_LEV_RX_DISPLAY);
	zassert_equal(d.wheel_mm, 2096u);
	zassert_equal(d.command, 0x0119u);
	zassert_equal(lev.page5.wheel_mm, 1500u);

	/* The next page 5 still carries the LEV's own circumference. */
	zassert_ok(radiant_profile_lev_request(&lev, 0x05u, 1u));
	zassert_equal(radiant_profile_lev_next(&lev, body), RADIANT_PROFILE_SLOT_DATA);
	zassert_ok(radiant_profile_lev_decode_page5(body, &got));
	zassert_equal(got.wheel_mm, 1500u);

	/* The same through apply_display(), which rx() calls. */
	memset(&d, 0, sizeof(d));
	zassert_ok(radiant_profile_lev_apply_display(&lev, vec_page16, &d));
	zassert_equal(d.wheel_mm, 2096u);
	zassert_equal(lev.page5.wheel_mm, 1500u);

	/* "Not set" is handed back as it is, with the command, and page 5 is
	 * still unchanged. */
	zassert_ok(radiant_profile_lev_encode_display(&not_set, unset));
	zassert_equal(radiant_profile_lev_rx(&lev, unset, &d), (int)RADIANT_PROFILE_LEV_RX_DISPLAY);
	zassert_equal(d.wheel_mm, RADIANT_PROFILE_LEV_WHEEL_NOT_SET);
	zassert_equal(lev.page5.wheel_mm, 1500u);
	zassert_equal(d.command, RADIANT_PROFILE_LEV_CMD_HIGH_BEAM);
	zassert_equal(d.travel_mode, RADIANT_PROFILE_LEV_TRAVEL_MODE_UNSET);

	/* A NULL out-parameter is fine. */
	zassert_ok(radiant_profile_lev_apply_display(&lev, vec_page16, NULL));
	zassert_equal(lev.page5.wheel_mm, 1500u);
	zassert_equal(radiant_profile_lev_apply_display(&lev, vec_page1, NULL), -EINVAL);

	/* The application accepts the circumference: only set_page5() makes
	 * page 5 report it. */
	zassert_ok(radiant_profile_lev_apply_display(&lev, vec_page16, &d));
	p5.wheel_mm = d.wheel_mm;
	radiant_profile_lev_set_page5(&lev, &p5);
	zassert_equal(lev.page5.wheel_mm, 2096u);
	zassert_ok(radiant_profile_lev_request(&lev, 0x05u, 1u));
	zassert_equal(radiant_profile_lev_next(&lev, body), RADIANT_PROFILE_SLOT_DATA);
	zassert_mem_equal(body, ((const uint8_t[]){0x05u, 0xFFu, 0x00u, 0x30u, 0xF8u, 0xFFu,
						    0xFFu, 0xFFu}),
			  8);
}

ZTEST(radiant_profile_lev_tx, test_rx_dispatch)
{
	uint8_t c80[8], c81[8];

	lev_setup(false, false);
	zassert_ok(radiant_profile_common_80(&disp_id, c80));
	zassert_ok(radiant_profile_common_81(&disp_id, c81));

	zassert_equal(radiant_profile_lev_rx(&lev, c80, NULL), (int)RADIANT_PROFILE_LEV_RX_COMMON);
	zassert_equal(radiant_profile_lev_rx(&lev, c81, NULL), (int)RADIANT_PROFILE_LEV_RX_COMMON);
	zassert_equal(radiant_profile_lev_rx(&lev, vec_page70, NULL),
		      (int)RADIANT_PROFILE_LEV_RX_REQUEST);
	zassert_equal(lev.request_page, 0x04u);
	zassert_equal(lev.request_left, 2u);
	zassert_equal(radiant_profile_lev_rx(&lev, vec_page1, NULL), -ENOTSUP);
	zassert_equal(radiant_profile_lev_rx(NULL, vec_page1, NULL), -EINVAL);
	zassert_equal(radiant_profile_lev_rx(&lev, NULL, NULL), -EINVAL);
}

/* ---------------------------------------------------------------------------
 * radiant_profile_lev_disp: the display
 * ---------------------------------------------------------------------------
 */

static struct radiant_profile_lev_disp disp;
static struct radiant_profile_lev_view view;

static void disp_setup(void)
{
	const struct radiant_profile_lev_disp_cfg cfg = {.id = disp_id};

	zassert_ok(radiant_profile_lev_disp_init(&disp, &cfg));
	radiant_profile_lev_view_init(&view);
}

/* Feed the display n received messages; count what it sends back. */
static void disp_rx_n(uint32_t n, uint32_t *broadcasts, uint32_t *acked)
{
	uint8_t body[8];
	uint32_t i;

	for (i = 0u; i < n; i++) {
		switch (radiant_profile_lev_disp_on_rx(&disp, body)) {
		case RADIANT_PROFILE_LEV_DISP_TX_BROADCAST:
			(*broadcasts)++;
			break;
		case RADIANT_PROFILE_LEV_DISP_TX_ACKED:
			(*acked)++;
			break;
		default:
			break;
		}
	}
}

ZTEST(radiant_profile_lev_disp, test_view_assembles_the_lev)
{
	uint8_t body[8];
	uint32_t i;
	struct radiant_profile_lev_page2 p2 = {.odometer = 5000u, .range_km = 30u, .speed = 100u};
	struct radiant_profile_lev_page5 p5 = {
		.modes_supported = radiant_profile_lev_pack_modes_supported(3u, 0u),
		.wheel_mm = 2096u};

	disp_setup();
	lev_setup(false, false);
	radiant_profile_lev_set_page2(&lev, &p2);
	radiant_profile_lev_set_page5(&lev, &p5);

	for (i = 0u; i < 40u; i++) {
		(void)radiant_profile_lev_next(&lev, body);
		zassert_ok(radiant_profile_lev_view_rx(&view, body));
	}

	zassert_equal(view.seen, RADIANT_PROFILE_LEV_SEEN_PAGE1 | RADIANT_PROFILE_LEV_SEEN_PAGE2 |
					 RADIANT_PROFILE_LEV_SEEN_PAGE3 |
					 RADIANT_PROFILE_LEV_SEEN_PAGE5 |
					 RADIANT_PROFILE_LEV_SEEN_80 | RADIANT_PROFILE_LEV_SEEN_81);
	zassert_equal(view.page2.odometer, 5000u);
	zassert_equal(view.page3.soc_pct, 87u);
	zassert_equal(view.page5.wheel_mm, 2096u);
	zassert_equal(view.id.manufacturer_id, 255u);
	zassert_equal(view.id.model_number, 0x1234u);
	zassert_equal(view.id.hw_revision, 1u);
	zassert_equal(view.id.sw_revision_main, 7u);
	zassert_equal(view.id.serial_number, 0xDEADBEEFu);
	zassert_equal(view.travel_mode, golden_page3().travel_mode);
	zassert_equal(view.gear, golden_page3().gear);

	/* Shared fields follow the page that carried them last: page 2 says
	 * 10.0 km/h while pages 1 and 3 say 25.3. */
	zassert_ok(radiant_profile_lev_view_rx(&view, vec_page2));
	zassert_equal(view.speed, SPEED_253);
	p2.speed = 100u;
	zassert_ok(radiant_profile_lev_encode_page2(&p2, body));
	zassert_ok(radiant_profile_lev_view_rx(&view, body));
	zassert_equal(view.speed, 100u);

	body[0] = 0xF0u; /* manufacturer-specific */
	zassert_equal(radiant_profile_lev_view_rx(&view, body), -ENOTSUP);
}

ZTEST(radiant_profile_lev_disp, test_view_ebike)
{
	const struct radiant_profile_lev_ebike e = {
		.charger = RADIANT_PROFILE_LEV_CHARGER_DISCONNECTED,
		.walk_assist = RADIANT_PROFILE_LEV_WALK_ACTIVE,
		.motor_w = 250,
		.motor_energy = 1234u,
	};
	uint8_t body[8];
	uint32_t i;

	disp_setup();
	zassert_equal(view.ebike.motor_w, RADIANT_PROFILE_LEV_MOTOR_W_UNKNOWN);
	lev_setup_cfg(false, false, true);
	zassert_ok(radiant_profile_lev_set_ebike(&lev, &e));
	for (i = 0u; i < 20u; i++) {
		(void)radiant_profile_lev_next(&lev, body);
		zassert_ok(radiant_profile_lev_view_rx(&view, body));
	}
	zassert_true((view.seen & RADIANT_PROFILE_LEV_SEEN_EBIKE) != 0u);
	zassert_equal(view.ebike.charger, e.charger);
	zassert_equal(view.ebike.walk_assist, e.walk_assist);
	zassert_equal(view.ebike.motor_w, 250);
	zassert_equal(view.ebike.motor_energy, 1234u);

	/* Somebody else's 0xFB neither counts as seen nor changes the view. */
	disp_setup();
	memcpy(body, vec_ebike, 8);
	body[1] = 0u;
	zassert_equal(radiant_profile_lev_view_rx(&view, body), -ENOTSUP);
	zassert_equal(view.seen, 0u);
	zassert_equal(view.ebike.motor_w, RADIANT_PROFILE_LEV_MOTOR_W_UNKNOWN);
}

ZTEST(radiant_profile_lev_disp, test_common_on_detection_then_every_20th)
{
	uint8_t body[8];
	uint8_t c80[8], c81[8];
	uint32_t i, sent_at = 0u, n = 0u;

	disp_setup();
	zassert_ok(radiant_profile_common_80(&disp_id, c80));
	zassert_ok(radiant_profile_common_81(&disp_id, c81));

	/* First message heard: page 80 at once. */
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, body),
		      RADIANT_PROFILE_LEV_DISP_TX_BROADCAST);
	zassert_mem_equal(body, c80, 8);

	for (i = 1u; i <= 100u; i++) {
		enum radiant_profile_lev_disp_tx tx = radiant_profile_lev_disp_on_rx(&disp, body);

		if (tx == RADIANT_PROFILE_LEV_DISP_TX_NONE) {
			continue;
		}
		zassert_equal(tx, RADIANT_PROFILE_LEV_DISP_TX_BROADCAST);
		zassert_equal(i - sent_at, RADIANT_PROFILE_LEV_DISP_COMMON_EVERY, "at %u", (unsigned int)i);
		zassert_mem_equal(body, (n % 2u == 0u) ? c81 : c80, 8);
		sent_at = i;
		n++;
	}
	zassert_equal(n, 5u);

	/* Lost and found again: a common page at once, whatever the count. */
	radiant_profile_lev_disp_lost(&disp);
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, body),
		      RADIANT_PROFILE_LEV_DISP_TX_BROADCAST);
}

ZTEST(radiant_profile_lev_disp, test_page_16_acked_and_retried)
{
	uint8_t body[8];
	uint32_t b = 0u, a = 0u;
	struct radiant_profile_lev_display p16 = {
		.wheel_mm = RADIANT_PROFILE_LEV_WHEEL_NOT_SET,
		.travel_mode = radiant_profile_lev_pack_travel_mode(4u, 0u),
		.command = RADIANT_PROFILE_LEV_CMD_LIGHT_ON,
		.manufacturer_id = 0xBEEFu, /* overridden by cfg.id */
	};
	uint32_t i;

	disp_setup();
	disp_rx_n(1u, &b, &a); /* detection common */

	zassert_ok(radiant_profile_lev_disp_send_display(&disp, &p16));
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, body), RADIANT_PROFILE_LEV_DISP_TX_ACKED);
	zassert_equal(body[0], 0x10u);
	zassert_equal(body[3], 0x20u);
	zassert_equal(body[4], 0x08u);
	zassert_equal(body[6] | (body[7] << 8), 0x0102u, "the display's own manufacturer id");

	/* In flight: nothing more acked until the outcome is known. */
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, body), RADIANT_PROFILE_LEV_DISP_TX_NONE);

	/* Three failures are re-sent, the fourth gives up. */
	for (i = 0u; i < RADIANT_PROFILE_LEV_DISP_RETRIES; i++) {
		zassert_ok(radiant_profile_lev_disp_tx_done(&disp, false));
		zassert_equal(radiant_profile_lev_disp_on_rx(&disp, body),
			      RADIANT_PROFILE_LEV_DISP_TX_ACKED);
		zassert_equal(body[0], 0x10u);
	}
	zassert_equal(radiant_profile_lev_disp_tx_done(&disp, false), -ETIMEDOUT);
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, body), RADIANT_PROFILE_LEV_DISP_TX_NONE);
	zassert_ok(radiant_profile_lev_disp_tx_done(&disp, false), "nothing in flight");

	/* A success clears it. */
	zassert_ok(radiant_profile_lev_disp_send_display(&disp, &p16));
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, body), RADIANT_PROFILE_LEV_DISP_TX_ACKED);
	zassert_ok(radiant_profile_lev_disp_tx_done(&disp, true));
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, body), RADIANT_PROFILE_LEV_DISP_TX_NONE);

	/* Invalid pages are refused at the queue. */
	p16.command = 0x8000u;
	zassert_equal(radiant_profile_lev_disp_send_display(&disp, &p16), -EINVAL);
}

ZTEST(radiant_profile_lev_disp, test_newer_command_supersedes_failed_one)
{
	uint8_t body[8];
	uint32_t b = 0u, a = 0u;
	struct radiant_profile_lev_display first = {
		.wheel_mm = RADIANT_PROFILE_LEV_WHEEL_NOT_SET,
		.travel_mode = RADIANT_PROFILE_LEV_TRAVEL_MODE_UNSET,
		.command = RADIANT_PROFILE_LEV_CMD_TURN_LEFT,
	};
	struct radiant_profile_lev_display second = first;

	second.command = RADIANT_PROFILE_LEV_CMD_TURN_RIGHT;

	disp_setup();
	disp_rx_n(1u, &b, &a);
	zassert_ok(radiant_profile_lev_disp_send_display(&disp, &first));
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, body), RADIANT_PROFILE_LEV_DISP_TX_ACKED);
	zassert_equal(body[4], RADIANT_PROFILE_LEV_CMD_TURN_LEFT);

	/* Queued while the first is on the air: it waits. */
	zassert_ok(radiant_profile_lev_disp_send_display(&disp, &second));
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, body), RADIANT_PROFILE_LEV_DISP_TX_NONE);

	/* The first fails: the newer command goes instead of a re-send. */
	zassert_ok(radiant_profile_lev_disp_tx_done(&disp, false));
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, body), RADIANT_PROFILE_LEV_DISP_TX_ACKED);
	zassert_equal(body[4], RADIANT_PROFILE_LEV_CMD_TURN_RIGHT);
	zassert_ok(radiant_profile_lev_disp_tx_done(&disp, true));
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, body), RADIANT_PROFILE_LEV_DISP_TX_NONE);
}

ZTEST(radiant_profile_lev_disp, test_acked_page_delays_common_by_one)
{
	uint8_t body[8];
	uint32_t b = 0u, a = 0u;

	disp_setup();
	disp_rx_n(1u, &b, &a);      /* common at detection */
	disp_rx_n(19u, &b, &a);     /* the 20th is next */
	zassert_equal(b, 1u);

	zassert_ok(radiant_profile_lev_disp_request(&disp, 0x05u, 1u));
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, body), RADIANT_PROFILE_LEV_DISP_TX_ACKED);
	zassert_ok(radiant_profile_lev_disp_tx_done(&disp, true));

	/* Held back once, then sent even with another request waiting. */
	zassert_ok(radiant_profile_lev_disp_request(&disp, 0x04u, 1u));
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, body),
		      RADIANT_PROFILE_LEV_DISP_TX_BROADCAST);
	zassert_equal(body[0], RADIANT_PROFILE_COMMON_PAGE_81);
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, body), RADIANT_PROFILE_LEV_DISP_TX_ACKED);
	zassert_equal(body[6], 0x04u);
}

ZTEST(radiant_profile_lev_disp, test_request_limits)
{
	uint8_t body[8];
	uint32_t b = 0u, a = 0u;

	disp_setup();
	zassert_equal(radiant_profile_lev_disp_request(&disp, 0x04u, 0u), -EINVAL);
	zassert_equal(radiant_profile_lev_disp_request(&disp, 0x04u, 5u), -EINVAL);
	zassert_equal(radiant_profile_lev_disp_request(&disp, 0x04u, 0x82u), -EINVAL,
		      "acknowledged replies may not be requested");

	zassert_ok(radiant_profile_lev_disp_request(&disp, 0x04u, 2u));
	disp_rx_n(1u, &b, &a);
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, body), RADIANT_PROFILE_LEV_DISP_TX_ACKED);
	zassert_mem_equal(body, vec_page70, 8);
}

/* The two ends together: the display's request reaches the LEV, which
 * answers on the next period; the display's page 16 reaches the application
 * but changes nothing until the application calls set_page5(). */
ZTEST(radiant_profile_lev_disp, test_display_page16_waits_for_application)
{
	uint8_t from_lev[8], from_disp[8];
	struct radiant_profile_lev_display got16;
	struct radiant_profile_lev_page5 p5 = {.wheel_mm = 1500u};
	struct radiant_profile_lev_display p16 = {
		.wheel_mm = 1990u,
		.travel_mode = RADIANT_PROFILE_LEV_TRAVEL_MODE_UNSET,
		.command = 0u,
	};
	struct radiant_profile_lev_page4 p4 = {.charge_cycles = 42u};

	disp_setup();
	lev_setup(false, true);
	radiant_profile_lev_set_page4(&lev, &p4);
	radiant_profile_lev_set_page5(&lev, &p5);

	(void)radiant_profile_lev_next(&lev, from_lev);
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, from_disp),
		      RADIANT_PROFILE_LEV_DISP_TX_BROADCAST);
	zassert_equal(radiant_profile_lev_rx(&lev, from_disp, NULL),
		      (int)RADIANT_PROFILE_LEV_RX_COMMON);

	zassert_ok(radiant_profile_lev_disp_send_display(&disp, &p16));
	zassert_ok(radiant_profile_lev_disp_request(&disp, 0x05u, 1u));

	(void)radiant_profile_lev_next(&lev, from_lev);
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, from_disp),
		      RADIANT_PROFILE_LEV_DISP_TX_ACKED);
	zassert_equal(radiant_profile_lev_rx(&lev, from_disp, &got16),
		      (int)RADIANT_PROFILE_LEV_RX_DISPLAY);
	zassert_equal(got16.wheel_mm, 1990u);
	zassert_equal(lev.page5.wheel_mm, 1500u);
	zassert_ok(radiant_profile_lev_disp_tx_done(&disp, true));

	(void)radiant_profile_lev_next(&lev, from_lev);
	zassert_equal(radiant_profile_lev_disp_on_rx(&disp, from_disp),
		      RADIANT_PROFILE_LEV_DISP_TX_ACKED);
	zassert_equal(radiant_profile_lev_rx(&lev, from_disp, NULL),
		      (int)RADIANT_PROFILE_LEV_RX_REQUEST);
	zassert_ok(radiant_profile_lev_disp_tx_done(&disp, true));

	zassert_equal(radiant_profile_lev_next(&lev, from_lev), RADIANT_PROFILE_SLOT_DATA);
	zassert_equal(from_lev[0], 0x05u);
	radiant_profile_lev_view_init(&view);
	zassert_ok(radiant_profile_lev_view_rx(&view, from_lev));
	zassert_equal(view.page5.wheel_mm, 1500u);

	/* The application accepts the circumference; the next page 5 reports it. */
	p5.wheel_mm = got16.wheel_mm;
	radiant_profile_lev_set_page5(&lev, &p5);
	zassert_ok(radiant_profile_lev_request(&lev, 0x05u, 1u));
	zassert_equal(radiant_profile_lev_next(&lev, from_lev), RADIANT_PROFILE_SLOT_DATA);
	zassert_ok(radiant_profile_lev_view_rx(&view, from_lev));
	zassert_equal(view.page5.wheel_mm, 1990u);
}

ZTEST_SUITE(radiant_profile_lev, NULL, NULL, NULL, NULL, NULL);
ZTEST_SUITE(radiant_profile_lev_tx, NULL, NULL, NULL, NULL, NULL);
ZTEST_SUITE(radiant_profile_lev_disp, NULL, NULL, NULL, NULL, NULL);
