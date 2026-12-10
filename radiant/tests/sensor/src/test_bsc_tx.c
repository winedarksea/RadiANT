/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The ANT+ Bike Speed and Cadence master (radiant_profile_bsc_tx.c) over
 * radiant_profile_sched: the combined 0x79 page every message, the 0x7A/0x7B
 * page 0 with a background page every 65th message rotating 1, 2, 3 (and 4),
 * the toggle every 4 messages, the periods, and every frame decoded back with
 * the receive-side decoders.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_profile_bsc.h>
#include <radiant/radiant_profile_bsc_tx.h>

ZTEST_SUITE(radiant_bsc_tx, NULL, NULL, NULL, NULL, NULL);

static struct radiant_profile_bsc_tx tx;

static void init_type(uint8_t type, bool battery)
{
	const struct radiant_profile_bsc_tx_cfg cfg = {
		.device_type = type,
		.manufacturer_id_8 = 0x2A,
		.serial_upper16 = 0x1234,
		.hw_version = 3,
		.sw_version = 7,
		.model_number_8 = 9,
		.battery_page = battery,
	};

	zassert_ok(radiant_profile_bsc_tx_init(&tx, &cfg));
}

ZTEST(radiant_bsc_tx, test_period_per_device_type)
{
	zassert_equal(radiant_profile_bsc_tx_period(0x79), 8086);
	zassert_equal(radiant_profile_bsc_tx_period(0x7A), 8102);
	zassert_equal(radiant_profile_bsc_tx_period(0x7B), 8118);
	zassert_equal(radiant_profile_bsc_tx_period(0x78), 0);
}

ZTEST(radiant_bsc_tx, test_init_refuses_other_types_and_null)
{
	struct radiant_profile_bsc_tx_cfg cfg = { .device_type = 0x0B };

	zassert_equal(radiant_profile_bsc_tx_init(&tx, &cfg), -EINVAL);
	zassert_equal(radiant_profile_bsc_tx_init(NULL, &cfg), -EINVAL);
	zassert_equal(radiant_profile_bsc_tx_init(&tx, NULL), -EINVAL);
	zassert_equal(radiant_profile_bsc_tx_next(NULL, (uint8_t[8]){ 0 }),
		      RADIANT_PROFILE_SLOT_IDLE);
}

ZTEST(radiant_bsc_tx, test_combined_every_message_including_slots_119_120)
{
	const struct radiant_profile_bsc_event cad = { .time_1024 = 0x1234, .revs = 0x0102 };
	const struct radiant_profile_bsc_event spd = { .time_1024 = 0xABCD, .revs = 0xFFFE };
	struct radiant_profile_bsc_event c2, s2;
	uint8_t body[8];

	init_type(0x79, true);
	radiant_profile_bsc_tx_set_crank(&tx, &cad);
	radiant_profile_bsc_tx_set_wheel(&tx, &spd);

	/* Two full 121-message cycles: no common page, no background page,
	 * no toggle - the same eight bytes every time. */
	for (int i = 0; i < 242; i++) {
		zassert_equal(radiant_profile_bsc_tx_next(&tx, body), RADIANT_PROFILE_SLOT_DATA,
			      "message %d", i);
		zassert_ok(radiant_profile_bsc_decode_combined(body, &c2, &s2));
		zassert_equal(c2.time_1024, 0x1234);
		zassert_equal(c2.revs, 0x0102);
		zassert_equal(s2.time_1024, 0xABCD);
		zassert_equal(s2.revs, 0xFFFE);
		zassert_false(radiant_profile_bsc_tx_toggle(&tx));
	}
	/* Spec vector: little-endian halves, cadence first. */
	zassert_mem_equal(body, ((uint8_t[]){ 0x34, 0x12, 0x02, 0x01, 0xCD, 0xAB, 0xFE, 0xFF }),
			  8);
}

ZTEST(radiant_bsc_tx, test_speed_rotation_and_toggle)
{
	const struct radiant_profile_bsc_event spd = { .time_1024 = 0x0400, .revs = 77 };
	struct radiant_profile_bsc_event ev;
	struct radiant_profile_bsc_pages tr = { 0 };
	uint8_t body[8];
	uint8_t want_bg[] = { 1, 2, 3, 1, 2, 3 };
	int bg = 0;

	init_type(0x7B, false);
	radiant_profile_bsc_tx_set_wheel(&tx, &spd);
	radiant_profile_bsc_tx_set_operating_time(&tx, 3601);

	for (uint32_t k = 0; k < 6u * 65u; k++) {
		bool toggle = ((k / 4u) & 1u) != 0u;
		int page;

		zassert_equal(radiant_profile_bsc_tx_toggle(&tx), toggle);
		zassert_equal(radiant_profile_bsc_tx_next(&tx, body), RADIANT_PROFILE_SLOT_DATA);
		zassert_equal((body[0] & 0x80u) != 0u, toggle, "message %u", k);
		/* Bytes 4..7 are the wheel event on every page. */
		zassert_ok(radiant_profile_bsc_decode_event(body, &ev));
		zassert_equal(ev.time_1024, 0x0400);
		zassert_equal(ev.revs, 77);

		page = body[0] & 0x7F;
		/* The receive-side validity tracker agrees once byte 0 moved. */
		(void)radiant_profile_bsc_page(&tr, body[0]);
		if (((k + 1u) % 65u) == 0u) {
			zassert_equal(page, want_bg[bg], "message %u", k);
			bg++;
		} else {
			zassert_equal(page, 0, "message %u", k);
		}
	}
	zassert_equal(bg, 6);
	zassert_equal(tr.state, 2);
}

ZTEST(radiant_bsc_tx, test_background_pages_decode)
{
	uint8_t body[8];
	uint32_t oper;
	uint8_t mfr, hw, sw, model, frac, coarse, status;
	uint16_t serial_hi;
	const struct radiant_profile_common_battery b = {
		.fractional_voltage = 0x80, .coarse_voltage = 3, .status = 2,
	};

	init_type(0x7A, true);
	radiant_profile_bsc_tx_set_operating_time(&tx, 7201); /* odd: 3600 units */
	radiant_profile_bsc_tx_set_battery(&tx, &b);

	for (int bg = 0; bg < 5; bg++) {
		for (int i = 0; i < 65; i++) {
			radiant_profile_bsc_tx_next(&tx, body);
		}
		switch (bg % 4) {
		case 0:
			zassert_ok(radiant_profile_bsc_decode_page1(body, &oper));
			zassert_equal(oper, 7200);
			break;
		case 1:
			zassert_ok(radiant_profile_bsc_decode_page2(body, &mfr, &serial_hi));
			zassert_equal(mfr, 0x2A);
			zassert_equal(serial_hi, 0x1234);
			break;
		case 2:
			zassert_ok(radiant_profile_bsc_decode_page3(body, &hw, &sw, &model));
			zassert_equal(hw, 3);
			zassert_equal(sw, 7);
			zassert_equal(model, 9);
			break;
		default:
			zassert_ok(radiant_profile_bsc_decode_page4(body, &frac, &coarse, &status));
			zassert_equal(frac, 0x80);
			zassert_equal(coarse, 3);
			zassert_equal(status, 2);
			/* Spec vector: reserved byte 1, then 0x80, 0x23. */
			zassert_equal(body[1], 0xFF);
			zassert_equal(body[3], 0x23);
			break;
		}
	}
	/* The fifth background page wrapped back to page 1. */
	zassert_equal(body[0] & 0x7F, 1);
}

ZTEST(radiant_bsc_tx, test_cadence_sends_crank_event_and_battery_defaults_invalid)
{
	const struct radiant_profile_bsc_event cad = { .time_1024 = 0x0222, .revs = 5 };
	const struct radiant_profile_bsc_event spd = { .time_1024 = 0x0999, .revs = 9 };
	struct radiant_profile_bsc_event ev;
	uint8_t body[8];
	uint8_t frac, coarse, status;

	init_type(0x7A, true);
	radiant_profile_bsc_tx_set_crank(&tx, &cad);
	radiant_profile_bsc_tx_set_wheel(&tx, &spd); /* not sent on 0x7A */
	zassert_equal(radiant_profile_bsc_tx_next(&tx, body), RADIANT_PROFILE_SLOT_DATA);
	zassert_mem_equal(body, ((uint8_t[]){ 0x00, 0xFF, 0xFF, 0xFF, 0x22, 0x02, 0x05, 0x00 }),
			  8);
	zassert_ok(radiant_profile_bsc_decode_event(body, &ev));
	zassert_equal(ev.revs, 5);

	/* Battery page before any set: voltage and status invalid. */
	for (int i = 0; i < 4 * 65 - 1; i++) {
		radiant_profile_bsc_tx_next(&tx, body);
	}
	zassert_ok(radiant_profile_bsc_decode_page4(body, &frac, &coarse, &status));
	zassert_equal(frac, 0xFF);
	zassert_equal(coarse, 0x0F);
	zassert_equal(status, 7);
}

ZTEST(radiant_bsc_tx, test_page4_codec_refuses_other_pages)
{
	uint8_t body[8] = { 0x03 };
	uint8_t a, b, c;
	const struct radiant_profile_bsc_event ev = { 0 };

	zassert_equal(radiant_profile_bsc_decode_page4(body, &a, &b, &c), -EINVAL);
	zassert_equal(radiant_profile_bsc_decode_page4(NULL, &a, &b, &c), -EINVAL);
	zassert_equal(radiant_profile_bsc_encode_page4(false, 0, 0, 0, NULL, body), -EINVAL);
	/* Masks: coarse to 4 bits, status to 3, toggle in bit 7. */
	zassert_ok(radiant_profile_bsc_encode_page4(true, 1, 0xFF, 0xFF, &ev, body));
	zassert_equal(body[0], 0x84);
	zassert_equal(body[3], 0x7F);
}
