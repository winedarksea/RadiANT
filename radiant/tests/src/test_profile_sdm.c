/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_sched.h>
#include <radiant/radiant_profile_sdm.h>

ZTEST(radiant_profile_sdm, test_the_channel_parameters_are_the_profiles_and_not_a_choice)
{
	/* Trap 1. Asserted as a value rather than trusted as a constant,
	 * because the failure mode of a wrong period is a channel that never
	 * opens with nothing anywhere naming the period as the reason - and
	 * 8070 (heart rate) and 8192 (FE-C) are both one digit away. */
	zassert_equal(RADIANT_PROFILE_SDM_PERIOD, 8134u, NULL);
	zassert_equal(RADIANT_PROFILE_SDM_DEVICE_TYPE, 0x7Cu, NULL);
	zassert_equal(RADIANT_PROFILE_SDM_TRANS_TYPE, 5u, NULL);

	/* Trap 3, as an assertion rather than as a comment: the summary page
	 * is 16 DECIMAL and the capabilities page is 22 DECIMAL, and the two
	 * hex values are each other's digits reversed. */
	zassert_equal(RADIANT_PROFILE_SDM_PAGE_SUMMARY, 0x10u, NULL);
	zassert_equal(RADIANT_PROFILE_SDM_PAGE_CAPABILITIES, 0x16u, NULL);
}

ZTEST(radiant_profile_sdm, test_status_byte_packs_four_two_bit_fields)
{
	uint8_t location;
	uint8_t battery;
	uint8_t health;
	uint8_t use_state;
	uint8_t status;

	status = radiant_profile_sdm_status(RADIANT_PROFILE_SDM_LOC_OTHER,
				    RADIANT_PROFILE_SDM_BATTERY_NEW,
				    RADIANT_PROFILE_SDM_HEALTH_OK,
				    RADIANT_PROFILE_SDM_USE_ACTIVE);
	/* location 2 in bits 7..6, everything else 0 but the use state. */
	zassert_equal(status, 0x81u, NULL);

	radiant_profile_sdm_status_split(status, &location, &battery, &health,
				 &use_state);
	zassert_equal(location, RADIANT_PROFILE_SDM_LOC_OTHER);
	zassert_equal(battery, RADIANT_PROFILE_SDM_BATTERY_NEW, NULL);
	zassert_equal(health, RADIANT_PROFILE_SDM_HEALTH_OK, NULL);
	zassert_equal(use_state, RADIANT_PROFILE_SDM_USE_ACTIVE, NULL);

	/* Each field is two bits and each is masked, so an out-of-range value
	 * cannot bleed into its neighbour - which is the failure that turns a
	 * health warning into a low battery. */
	status = radiant_profile_sdm_status(0xFFu, 0u, 0u, 0u);
	zassert_equal(status, 0xC0u, NULL);
}

ZTEST(radiant_profile_sdm, test_speed_splits_into_a_nibble_and_a_256th)
{
	uint8_t  int_mps;
	uint8_t  frac_256;

	/* 3.000 m/s: three whole metres and no fraction. */
	zassert_equal(radiant_profile_sdm_speed_split(3000u, &int_mps, &frac_256), 0,
		      NULL);
	zassert_equal(int_mps, 3u, NULL);
	zassert_equal(frac_256, 0u, NULL);

	/* 3.500 m/s: 0.5 x 256 = 128 exactly. */
	zassert_equal(radiant_profile_sdm_speed_split(3500u, &int_mps, &frac_256), 0,
		      NULL);
	zassert_equal(int_mps, 3u, NULL);
	zassert_equal(frac_256, 128u, NULL);

	/* The integer part is a NIBBLE. Anything above 15.996 m/s is refused
	 * rather than wrapped: a wrapped 16 m/s is a stopped treadmill on a
	 * receiver's screen. */
	zassert_equal(radiant_profile_sdm_speed_split(RADIANT_PROFILE_SDM_SPEED_MAX_MM_S + 1u,
					      &int_mps, &frac_256),
		      -EINVAL, NULL);

	/* Round-trip to within the field's own resolution (1/256 m/s is
	 * ~3.9 mm/s, so a millimetre-per-second input cannot survive exactly
	 * and demanding that it does would be testing the wrong thing). */
	for (uint32_t mm = 0; mm <= 6000u; mm += 137u) {
		uint32_t back;

		zassert_equal(radiant_profile_sdm_speed_split(mm, &int_mps, &frac_256),
			      0, NULL);
		back = radiant_profile_sdm_speed_mm_s(int_mps, frac_256);
		zassert_true(back <= mm && (mm - back) <= 4u);
	}
}

ZTEST(radiant_profile_sdm, test_default_page_layout_and_round_trip)
{
	struct radiant_profile_sdm_default in;
	struct radiant_profile_sdm_default out;
	uint8_t                    body[8];

	memset(&in, 0, sizeof(in));
	in.time_frac_200 = 100u; /* 0.5 s */
	in.time_s = 42u;
	in.distance_m = 200u;
	in.distance_frac_16 = 8u; /* 0.5 m */
	in.speed_int_mps = 3u;
	in.speed_frac_256 = 128u;
	in.strides = 77u;
	in.latency_32 = 4u; /* 0.125 s */

	zassert_equal(radiant_profile_sdm_encode_default(&in, body), 0, NULL);
	zassert_equal(body[0], RADIANT_PROFILE_SDM_PAGE_DEFAULT, NULL);
	zassert_equal(body[1], 100u, NULL);
	zassert_equal(body[2], 42u, NULL);
	zassert_equal(body[3], 200u, NULL);
	/* Byte 4 is TWO fields: distance fraction high, speed integer low.
	 * 8 << 4 | 3 = 0x83, and a swap here reads 0.1875 m and 8 m/s. */
	zassert_equal(body[4], 0x83u, NULL);
	zassert_equal(body[5], 128u, NULL);
	zassert_equal(body[6], 77u, NULL);
	zassert_equal(body[7], 4u, NULL);

	zassert_equal(radiant_profile_sdm_decode_default(body, &out), 0, NULL);
	zassert_mem_equal(&out, &in, sizeof(out), NULL);

	/* Neither nibble may overflow into the other. */
	in.distance_frac_16 = 16u;
	zassert_equal(radiant_profile_sdm_encode_default(&in, body), -EINVAL, NULL);
	in.distance_frac_16 = 8u;
	in.speed_int_mps = 16u;
	zassert_equal(radiant_profile_sdm_encode_default(&in, body), -EINVAL, NULL);
}

ZTEST(radiant_profile_sdm, test_reserved_bytes_are_all_ones_unused_fields_zero)
{
	struct radiant_profile_sdm_supplementary in;
	uint8_t                          body[8];

	memset(&in, 0, sizeof(in));
	in.cadence_strides_min = 85u;
	in.speed_int_mps = 3u;
	in.status = radiant_profile_sdm_status(RADIANT_PROFILE_SDM_LOC_OTHER,
				       RADIANT_PROFILE_SDM_BATTERY_NEW,
				       RADIANT_PROFILE_SDM_HEALTH_OK,
				       RADIANT_PROFILE_SDM_USE_ACTIVE);

	zassert_equal(radiant_profile_sdm_encode_supplementary(RADIANT_PROFILE_SDM_PAGE_BASE,
						       &in, body),
		      0, NULL);
	/* TRAP 2 has two halves. RESERVED bytes are 0xFF (Rev 1.6 Table 8:
	 * page 2 bytes 1, 2 and 6)... */
	zassert_equal(body[1], 0xFFu, NULL);
	zassert_equal(body[2], 0xFFu, NULL);
	zassert_equal(body[6], 0xFFu);
	/* ...and an unused MEASUREMENT field is 0x00, never the familiar
	 * sentinel: the cadence fraction and the speed fraction were not set. */
	zassert_equal(body[4] >> 4, 0u);
	zassert_equal(body[5], 0x00u);

	zassert_equal(radiant_profile_sdm_encode_supplementary(RADIANT_PROFILE_SDM_PAGE_CALORIES,
							       &in, body),
		      0, NULL);
	/* Table 9: page 3 bytes 1 and 2. */
	zassert_equal(body[1], 0xFFu, NULL);
	zassert_equal(body[2], 0xFFu, NULL);
}

ZTEST(radiant_profile_sdm, test_pages_2_and_3_differ_in_exactly_one_byte)
{
	struct radiant_profile_sdm_supplementary in;
	struct radiant_profile_sdm_supplementary out;
	uint8_t                          base[8];
	uint8_t                          cal[8];

	memset(&in, 0, sizeof(in));
	in.cadence_strides_min = 85u;
	in.cadence_frac_16 = 8u;
	in.speed_int_mps = 3u;
	in.speed_frac_256 = 64u;
	in.calories = 123u;
	in.status = 0x81u;

	zassert_equal(radiant_profile_sdm_encode_supplementary(RADIANT_PROFILE_SDM_PAGE_BASE,
						       &in, base),
		      0, NULL);
	zassert_equal(radiant_profile_sdm_encode_supplementary(
			      RADIANT_PROFILE_SDM_PAGE_CALORIES, &in, cal),
		      0, NULL);

	zassert_equal(base[0], RADIANT_PROFILE_SDM_PAGE_BASE, NULL);
	zassert_equal(cal[0], RADIANT_PROFILE_SDM_PAGE_CALORIES, NULL);
	zassert_equal(base[6], 0xFFu, NULL); /* reserved, Table 8 */
	zassert_equal(cal[6], 123u, NULL);
	/* Everything between the page number and the calories byte is
	 * identical, which is what makes one template correct. */
	zassert_mem_equal(&base[1], &cal[1], 5u, NULL);
	zassert_equal(base[7], cal[7], NULL);

	zassert_equal(radiant_profile_sdm_decode_supplementary(cal, &out), 0, NULL);
	zassert_equal(out.cadence_strides_min, 85u, NULL);
	zassert_equal(out.cadence_frac_16, 8u, NULL);
	zassert_equal(out.calories, 123u, NULL);

	/* Page 2 carries no calories, so the decoder reports zero rather than
	 * whatever the reserved byte happened to hold. */
	zassert_equal(radiant_profile_sdm_decode_supplementary(base, &out), 0, NULL);
	zassert_equal(out.calories, 0u, NULL);

	zassert_equal(radiant_profile_sdm_encode_supplementary(RADIANT_PROFILE_SDM_PAGE_DEFAULT,
						       &in, base),
		      -EINVAL);
}

ZTEST(radiant_profile_sdm, test_summary_page_is_wider_than_page_1s_accumulators)
{
	struct radiant_profile_sdm_summary in;
	struct radiant_profile_sdm_summary out;
	uint8_t                    body[8];

	memset(&in, 0, sizeof(in));
	in.strides = 0x123456u;      /* 24 bits, LE */
	in.distance_256 = 0x89ABCDEFu; /* 1/256 m, 32 bits, LE */

	zassert_equal(radiant_profile_sdm_encode_summary(&in, body), 0, NULL);
	zassert_equal(body[0], RADIANT_PROFILE_SDM_PAGE_SUMMARY, NULL);
	zassert_equal(body[1], 0x56u, NULL);
	zassert_equal(body[2], 0x34u, NULL);
	zassert_equal(body[3], 0x12u, NULL);
	zassert_equal(body[4], 0xEFu, NULL);
	zassert_equal(body[7], 0x89u, NULL);

	zassert_equal(radiant_profile_sdm_decode_summary(body, &out), 0, NULL);
	zassert_equal(out.strides, 0x123456u, NULL);
	zassert_equal(out.distance_256, 0x89ABCDEFu, NULL);

	/* 24 bits means 24 bits: truncating would restart a session total
	 * mid-run, which is worse than refusing. */
	in.strides = 0x1000000u;
	zassert_equal(radiant_profile_sdm_encode_summary(&in, body), -EINVAL, NULL);
}

ZTEST(radiant_profile_sdm, test_capabilities_page_is_the_validity_convention)
{
	struct radiant_profile_sdm_capabilities in;
	struct radiant_profile_sdm_capabilities out;
	uint8_t                         body[8];

	in.flags = RADIANT_PROFILE_SDM_CAP_TIME | RADIANT_PROFILE_SDM_CAP_DISTANCE |
		   RADIANT_PROFILE_SDM_CAP_SPEED | RADIANT_PROFILE_SDM_CAP_CADENCE;

	zassert_equal(radiant_profile_sdm_encode_capabilities(&in, body), 0, NULL);
	zassert_equal(body[0], RADIANT_PROFILE_SDM_PAGE_CAPABILITIES, NULL);
	zassert_equal(body[1], 0x17u, NULL);
	/* Table 11: "Set all bytes to 0xFF". */
	for (size_t i = 2; i < 8u; i++) {
		zassert_equal(body[i], 0xFFu);
	}

	zassert_equal(radiant_profile_sdm_decode_capabilities(body, &out), 0, NULL);
	zassert_equal(out.flags, in.flags, NULL);
}

/* ── The accumulators, where three denominators meet ────────────────────── */

ZTEST(radiant_profile_sdm, test_accumulators_use_the_right_denominator_each)
{
	struct radiant_profile_sdm     sdm;
	struct radiant_profile_sdm_cfg cfg;
	uint8_t                body[8];
	struct radiant_profile_sdm_default page1;

	memset(&cfg, 0, sizeof(cfg));
	cfg.location = RADIANT_PROFILE_SDM_LOC_OTHER;
	zassert_equal(radiant_profile_sdm_init(&sdm, &cfg), 0, NULL);

	/* 42.500 s, 1234.500 m, 999 strides. */
	radiant_profile_sdm_set_accumulators(&sdm, 42500u, 1234500u, 999u, 4u);

	/* The very first slot of the cycle is page 1. */
	zassert_equal(radiant_profile_sdm_next(&sdm, body), RADIANT_PROFILE_SLOT_DATA, NULL);
	zassert_equal(radiant_profile_sdm_decode_default(body, &page1), 0, NULL);

	zassert_equal(page1.time_s, 42u, NULL);
	zassert_equal(page1.time_frac_200, 100u);
	zassert_equal(page1.distance_m, 1234u % 256u);
	zassert_equal(page1.distance_frac_16, 8u);
	zassert_equal(page1.strides, 999u % 256u, NULL);
	zassert_equal(page1.latency_32, 4u, NULL);
}

/* ── The interleave ─────────────────────────────────────────────────────── */

#define SDM_RUN_MESSAGES 264u

ZTEST(radiant_profile_sdm, test_interleave_is_1_1_x_x_with_each_common_page_twice)
{
	struct radiant_profile_sdm     sdm;
	struct radiant_profile_sdm_cfg cfg;
	uint8_t                pages[SDM_RUN_MESSAGES];
	uint8_t                body[8];
	uint32_t               n_80 = 0u;
	uint32_t               n_81 = 0u;
	uint32_t               doubles = 0u;
	uint32_t               n_page2 = 0u;
	uint32_t               n_page3 = 0u;

	memset(&cfg, 0, sizeof(cfg));
	cfg.id.manufacturer_id = 255u;
	cfg.location = RADIANT_PROFILE_SDM_LOC_OTHER;
	cfg.caps.flags = RADIANT_PROFILE_SDM_CAP_SPEED | RADIANT_PROFILE_SDM_CAP_DISTANCE |
			 RADIANT_PROFILE_SDM_CAP_CALORIES;
	zassert_equal(radiant_profile_sdm_init(&sdm, &cfg), 0, NULL);

	for (uint32_t i = 0; i < SDM_RUN_MESSAGES; i++) {
		enum radiant_profile_slot_kind kind = radiant_profile_sdm_next(&sdm, body);

		zassert_not_equal(kind, RADIANT_PROFILE_SLOT_IDLE, NULL);
		pages[i] = body[0];

		if (body[0] == RADIANT_PROFILE_COMMON_PAGE_80 ||
		    body[0] == RADIANT_PROFILE_COMMON_PAGE_81) {
			zassert_equal(kind,
				      (body[0] == RADIANT_PROFILE_COMMON_PAGE_80)
					      ? RADIANT_PROFILE_SLOT_COMMON_80
					      : RADIANT_PROFILE_SLOT_COMMON_81,
				      NULL);
			if (body[0] == RADIANT_PROFILE_COMMON_PAGE_80) {
				n_80++;
			} else {
				n_81++;
			}
			if (i > 0u && pages[i - 1u] == body[0]) {
				doubles++;
			}
		} else if (body[0] == RADIANT_PROFILE_SDM_PAGE_BASE) {
			n_page2++;
		} else if (body[0] == RADIANT_PROFILE_SDM_PAGE_CALORIES) {
			n_page3++;
		}
	}

	/* 1, 1, X, X - the first two messages of every four-message group are
	 * page 1, which is what carries the stride and distance accumulators a
	 * receiver differences. */
	for (uint32_t i = 0; i < RADIANT_PROFILE_SDM_DATA_MESSAGES; i++) {
		if ((i % RADIANT_PROFILE_SDM_GROUP_SLOTS) < 2u) {
			zassert_equal(pages[i], RADIANT_PROFILE_SDM_PAGE_DEFAULT, "message %u", i);
		} else {
			zassert_true(pages[i] == RADIANT_PROFILE_SDM_PAGE_BASE ||
					     pages[i] ==
						     RADIANT_PROFILE_SDM_PAGE_CALORIES);
		}
	}

	/* Messages 64 and 65 of a 66-message cycle carry ONE common page twice
	 * (Rev 1.6 6.3.1): 80, 80 in the first cycle and 81, 81 in the next. */
	zassert_equal(pages[RADIANT_PROFILE_SDM_DATA_MESSAGES], RADIANT_PROFILE_COMMON_PAGE_80,
		      NULL);
	zassert_equal(pages[RADIANT_PROFILE_SDM_DATA_MESSAGES + 1u],
		      RADIANT_PROFILE_COMMON_PAGE_80, NULL);
	zassert_equal(pages[RADIANT_PROFILE_SDM_CYCLE + RADIANT_PROFILE_SDM_DATA_MESSAGES],
		      RADIANT_PROFILE_COMMON_PAGE_81, NULL);
	zassert_equal(pages[RADIANT_PROFILE_SDM_CYCLE + RADIANT_PROFILE_SDM_DATA_MESSAGES + 1u],
		      RADIANT_PROFILE_COMMON_PAGE_81, NULL);
	zassert_equal(n_80, n_81, NULL);
	zassert_equal(doubles * 2u, n_80 + n_81);
	zassert_equal(n_80 + n_81, 2u * (SDM_RUN_MESSAGES / RADIANT_PROFILE_SDM_CYCLE), NULL);

	/* The point of "twice consecutively": a receiver at the 2 Hz minimum
	 * hears every other message, and on EITHER phase it must still get
	 * both 80 and 81. With 80 then 81 in one cycle and an even cycle
	 * length, one phase only ever heard 80 and the other only 81. */
	for (uint32_t phase = 0u; phase < 2u; phase++) {
		bool got_80 = false;
		bool got_81 = false;

		for (uint32_t i = phase; i < SDM_RUN_MESSAGES; i += 2u) {
			got_80 = got_80 || (pages[i] == RADIANT_PROFILE_COMMON_PAGE_80);
			got_81 = got_81 || (pages[i] == RADIANT_PROFILE_COMMON_PAGE_81);
		}
		zassert_true(got_80 && got_81, "phase %u", phase);
	}

	/* Pages 2 and 3 share the X slots evenly, group by group. */
	zassert_true(n_page2 > 0u && n_page3 > 0u, NULL);
	zassert_true((n_page2 > n_page3 ? n_page2 - n_page3
					: n_page3 - n_page2) <= 4u);

	/* And the phase survives the pair: message 66 starts a fresh group at
	 * slot 0, not two slots into one. This is the assertion that fails if
	 * the two-message pair is allowed to shift a four-message grid. */
	zassert_equal(pages[RADIANT_PROFILE_SDM_CYCLE], RADIANT_PROFILE_SDM_PAGE_DEFAULT, NULL);
	zassert_equal(pages[RADIANT_PROFILE_SDM_CYCLE + 1u], RADIANT_PROFILE_SDM_PAGE_DEFAULT,
		      NULL);
}

ZTEST(radiant_profile_sdm, test_on_request_takes_one_x_pair)
{
	struct radiant_profile_sdm     sdm;
	struct radiant_profile_sdm_cfg cfg;
	uint8_t                body[8];
	uint8_t                pages[16];
	uint32_t               seen = 0u;
	uint32_t               page1_seen = 0u;

	memset(&cfg, 0, sizeof(cfg));
	cfg.location = RADIANT_PROFILE_SDM_LOC_OTHER;
	cfg.caps.flags = RADIANT_PROFILE_SDM_CAP_SPEED;
	zassert_equal(radiant_profile_sdm_init(&sdm, &cfg), 0, NULL);

	zassert_equal(radiant_profile_sdm_request(&sdm, RADIANT_PROFILE_SDM_PAGE_CAPABILITIES,
					  2u),
		      0, NULL);
	zassert_equal(radiant_profile_sdm_request(&sdm, RADIANT_PROFILE_SDM_PAGE_DEFAULT, 1u),
		      -ENOTSUP);

	for (uint32_t i = 0; i < 16u; i++) {
		(void)radiant_profile_sdm_next(&sdm, body);
		pages[i] = body[0];
		if (body[0] == RADIANT_PROFILE_SDM_PAGE_CAPABILITIES) {
			seen++;
		} else if (body[0] == RADIANT_PROFILE_SDM_PAGE_DEFAULT) {
			page1_seen++;
		}
	}

	/* Both copies in the first X pair, back to back (6.3.1 "twice
	 * consecutively"): one even and one odd message, so a 2 Hz display
	 * hears it on either phase. Page 1's pairs are untouched. */
	zassert_equal(seen, 2u, NULL);
	zassert_equal(pages[2], RADIANT_PROFILE_SDM_PAGE_CAPABILITIES);
	zassert_equal(pages[3], RADIANT_PROFILE_SDM_PAGE_CAPABILITIES);
	zassert_equal(page1_seen, 8u);

	/* A request that lands between slots 2 and 3 waits for the next pair
	 * instead of starting an unpaired copy at slot 3. */
	zassert_equal(radiant_profile_sdm_init(&sdm, &cfg), 0, NULL);
	for (uint32_t i = 0; i < 3u; i++) {
		(void)radiant_profile_sdm_next(&sdm, body);
	}
	zassert_equal(radiant_profile_sdm_request(&sdm, RADIANT_PROFILE_SDM_PAGE_CAPABILITIES,
					  2u),
		      0, NULL);
	for (uint32_t i = 3u; i < 16u; i++) {
		(void)radiant_profile_sdm_next(&sdm, body);
		pages[i] = body[0];
	}
	zassert_not_equal(pages[3], RADIANT_PROFILE_SDM_PAGE_CAPABILITIES);
	zassert_equal(pages[6], RADIANT_PROFILE_SDM_PAGE_CAPABILITIES);
	zassert_equal(pages[7], RADIANT_PROFILE_SDM_PAGE_CAPABILITIES);

	/* The same when an older request holds the pair: page 22's first copy
	 * went out at slot 2, page 16 replaces it before slot 3, and page 16
	 * still waits for the next pair. */
	zassert_equal(radiant_profile_sdm_init(&sdm, &cfg), 0, NULL);
	zassert_equal(radiant_profile_sdm_request(&sdm, RADIANT_PROFILE_SDM_PAGE_CAPABILITIES,
					  2u),
		      0, NULL);
	for (uint32_t i = 0; i < 3u; i++) {
		(void)radiant_profile_sdm_next(&sdm, body);
		pages[i] = body[0];
	}
	zassert_equal(pages[2], RADIANT_PROFILE_SDM_PAGE_CAPABILITIES);
	zassert_equal(radiant_profile_sdm_request(&sdm, RADIANT_PROFILE_SDM_PAGE_SUMMARY, 2u),
		      0, NULL);
	for (uint32_t i = 3u; i < 16u; i++) {
		(void)radiant_profile_sdm_next(&sdm, body);
		pages[i] = body[0];
	}
	zassert_equal(pages[3], RADIANT_PROFILE_SDM_PAGE_BASE);
	zassert_equal(pages[6], RADIANT_PROFILE_SDM_PAGE_SUMMARY);
	zassert_equal(pages[7], RADIANT_PROFILE_SDM_PAGE_SUMMARY);
}

ZTEST(radiant_profile_sdm, test_no_page_3_without_a_calorie_figure)
{
	struct radiant_profile_sdm     sdm;
	struct radiant_profile_sdm_cfg cfg;
	uint8_t                body[8];
	uint32_t               n_page2 = 0u;

	/* Table 9: if page 3 is used its calorie byte "must be set". A node
	 * whose page 22 says calories are not valid sends no page 3 at all;
	 * every X slot is page 2. */
	memset(&cfg, 0, sizeof(cfg));
	cfg.location = RADIANT_PROFILE_SDM_LOC_OTHER;
	cfg.caps.flags = RADIANT_PROFILE_SDM_CAP_SPEED | RADIANT_PROFILE_SDM_CAP_CADENCE;
	zassert_equal(radiant_profile_sdm_init(&sdm, &cfg), 0, NULL);
	radiant_profile_sdm_set_calories(&sdm, 42u);

	for (uint32_t i = 0; i < SDM_RUN_MESSAGES; i++) {
		(void)radiant_profile_sdm_next(&sdm, body);
		zassert_not_equal(body[0], RADIANT_PROFILE_SDM_PAGE_CALORIES, "message %u", i);
		if (body[0] == RADIANT_PROFILE_SDM_PAGE_BASE) {
			n_page2++;
		}
	}
	/* 16 groups a cycle, two X slots each, four cycles. */
	zassert_equal(n_page2, 4u * 16u * 2u);
}

ZTEST(radiant_profile_sdm, test_page_70_schedules_the_requested_page)
{
	struct radiant_profile_sdm     sdm;
	struct radiant_profile_sdm_cfg cfg;
	uint8_t                body[8];
	uint32_t               seen = 0u;
	/* Common page 70: reserved, reserved, descriptor 1, descriptor 2,
	 * "send 2 times", page 22 decimal, command type 1. */
	uint8_t req[8] = { 0x46u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x02u, 0x16u, 0x01u };

	memset(&cfg, 0, sizeof(cfg));
	cfg.location = RADIANT_PROFILE_SDM_LOC_OTHER;
	cfg.caps.flags = RADIANT_PROFILE_SDM_CAP_SPEED | RADIANT_PROFILE_SDM_CAP_CADENCE;
	zassert_equal(radiant_profile_sdm_init(&sdm, &cfg), 0, NULL);

	zassert_equal(radiant_profile_sdm_handle_request(&sdm, req), 0);
	for (uint32_t i = 0; i < 16u; i++) {
		(void)radiant_profile_sdm_next(&sdm, body);
		if (body[0] == RADIANT_PROFILE_SDM_PAGE_CAPABILITIES) {
			seen++;
			zassert_equal(body[1], cfg.caps.flags);
		}
	}
	zassert_equal(seen, 2u);

	/* 0x80, "until acknowledged": acknowledged copies, bounded. */
	req[5] = 0x80u;
	zassert_equal(radiant_profile_sdm_handle_request(&sdm, req), 0);
	zassert_equal(sdm.on_request_left, RADIANT_PROFILE_SDM_REQUEST_UNTIL_ACK_MAX);
	zassert_true(sdm.on_request_acked);
	zassert_true(sdm.on_request_until_ack);

	/* 0x00 is invalid; a page this master does not keep is not served;
	 * only command type 1; only page 70. */
	req[5] = 0x00u;
	zassert_equal(radiant_profile_sdm_handle_request(&sdm, req), -EINVAL);
	req[5] = 0x01u;
	req[6] = RADIANT_PROFILE_SDM_PAGE_DEFAULT;
	zassert_equal(radiant_profile_sdm_handle_request(&sdm, req), -ENOTSUP);
	req[6] = RADIANT_PROFILE_SDM_PAGE_SUMMARY;
	req[7] = 0x02u;
	zassert_equal(radiant_profile_sdm_handle_request(&sdm, req), -ENOTSUP);
	req[7] = 0x01u;
	req[0] = 0x47u;
	zassert_equal(radiant_profile_sdm_handle_request(&sdm, req), -EINVAL);
	zassert_equal(radiant_profile_sdm_handle_request(NULL, req), -EINVAL);
}

/* Advance to the next on-request copy, reporting `ack` for every acknowledged
 * reply on the way, as a node does on EVENT_TRANSFER_TX_COMPLETED/_FAILED.
 * Returns the message index of the copy, or UINT32_MAX if none came within
 * `limit` messages. */
static uint32_t next_reply(struct radiant_profile_sdm *sdm, uint8_t page, bool ack,
			   uint32_t limit, bool *acked)
{
	uint8_t body[8];

	for (uint32_t i = 0; i < limit; i++) {
		(void)radiant_profile_sdm_next(sdm, body);
		bool is_acked = radiant_profile_sdm_reply_acked(sdm);

		if (body[0] != page) {
			zassert_false(is_acked, "a rotation page marked acknowledged");
			continue;
		}
		*acked = is_acked;
		radiant_profile_sdm_reply_result(sdm, ack);
		return i;
	}
	return UINT32_MAX;
}

ZTEST(radiant_profile_sdm, test_page_70_acknowledged_reply)
{
	struct radiant_profile_sdm     sdm;
	struct radiant_profile_sdm_cfg cfg;
	uint8_t                        body[8];
	bool                           acked = false;
	uint32_t                       copies = 0u;
	/* Byte 5 bit 7 set, count 2: two acknowledged copies of page 22. */
	uint8_t req[8] = { 0x46u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x82u, 0x16u, 0x01u };

	memset(&cfg, 0, sizeof(cfg));
	cfg.location = RADIANT_PROFILE_SDM_LOC_OTHER;
	cfg.caps.flags = RADIANT_PROFILE_SDM_CAP_SPEED;
	zassert_equal(radiant_profile_sdm_init(&sdm, &cfg), 0, NULL);

	/* Count N with bit 7: N acknowledged copies, success or not - the count
	 * is the display's, and only 0x80 stops early. */
	zassert_equal(radiant_profile_sdm_handle_request(&sdm, req), 0);
	while (next_reply(&sdm, RADIANT_PROFILE_SDM_PAGE_CAPABILITIES, true, 16u, &acked) !=
	       UINT32_MAX) {
		zassert_true(acked);
		copies++;
	}
	zassert_equal(copies, 2u);

	/* Bit 7 clear: broadcast, never marked. */
	req[5] = 0x02u;
	zassert_equal(radiant_profile_sdm_handle_request(&sdm, req), 0);
	zassert_not_equal(next_reply(&sdm, RADIANT_PROFILE_SDM_PAGE_CAPABILITIES, true, 16u,
				     &acked),
			  UINT32_MAX);
	zassert_false(acked);

	/* 0x80: failures keep it going, the first success stops it - and the
	 * group's second X slot is page 2 again, not another copy. */
	zassert_equal(radiant_profile_sdm_init(&sdm, &cfg), 0, NULL);
	req[5] = 0x80u;
	zassert_equal(radiant_profile_sdm_handle_request(&sdm, req), 0);
	for (uint32_t n = 0; n < 3u; n++) {
		zassert_not_equal(next_reply(&sdm, RADIANT_PROFILE_SDM_PAGE_CAPABILITIES, false,
					     16u, &acked),
				  UINT32_MAX, "failed copy %u", n);
		zassert_true(acked);
	}
	/* Copy 4 is the second X slot of the second group: slot 3. */
	zassert_equal(next_reply(&sdm, RADIANT_PROFILE_SDM_PAGE_CAPABILITIES, true, 16u,
				 &acked),
		      0u);
	zassert_equal(sdm.on_request_left, 0u);
	zassert_equal(next_reply(&sdm, RADIANT_PROFILE_SDM_PAGE_CAPABILITIES, true, 64u,
				 &acked),
		      UINT32_MAX);

	/* Copy 1 acknowledged at slot 2: slot 3 carries page 2. */
	zassert_equal(radiant_profile_sdm_init(&sdm, &cfg), 0, NULL);
	zassert_equal(radiant_profile_sdm_handle_request(&sdm, req), 0);
	zassert_equal(next_reply(&sdm, RADIANT_PROFILE_SDM_PAGE_CAPABILITIES, true, 16u,
				 &acked),
		      2u);
	(void)radiant_profile_sdm_next(&sdm, body);
	zassert_equal(body[0], RADIANT_PROFILE_SDM_PAGE_BASE);
	zassert_false(radiant_profile_sdm_reply_acked(&sdm));

	/* 0x80 to a display that never acknowledges: bounded. */
	zassert_equal(radiant_profile_sdm_init(&sdm, &cfg), 0, NULL);
	zassert_equal(radiant_profile_sdm_handle_request(&sdm, req), 0);
	copies = 0u;
	while (next_reply(&sdm, RADIANT_PROFILE_SDM_PAGE_CAPABILITIES, false, 16u, &acked) !=
	       UINT32_MAX) {
		copies++;
	}
	zassert_equal(copies, RADIANT_PROFILE_SDM_REQUEST_UNTIL_ACK_MAX);

	/* A new request while an acknowledged copy is in flight is not
	 * cancelled by the old copy's success. */
	zassert_equal(radiant_profile_sdm_init(&sdm, &cfg), 0, NULL);
	zassert_equal(radiant_profile_sdm_handle_request(&sdm, req), 0);
	for (uint32_t i = 0; i < 3u; i++) {
		(void)radiant_profile_sdm_next(&sdm, body);
	}
	zassert_true(radiant_profile_sdm_reply_acked(&sdm));
	zassert_equal(radiant_profile_sdm_handle_request(&sdm, req), 0);
	radiant_profile_sdm_reply_result(&sdm, true);
	zassert_equal(sdm.on_request_left, RADIANT_PROFILE_SDM_REQUEST_UNTIL_ACK_MAX);

	/* NULL is safe on both new calls. */
	zassert_false(radiant_profile_sdm_reply_acked(NULL));
	radiant_profile_sdm_reply_result(NULL, true);
}

/*
 * The golden vectors, which are the same bytes
 * tools/vectors/treadmill-pages.antcap holds and tools/test_compat_capture.py
 * asserts from the Python side. Hand computed from the scalings radiant_profile_sdm.h
 * states, so a change that breaks one implementation and not the other is a
 * disagreement between the two rather than a rewrite of both at once.
 */
static const uint8_t golden_sdm_page_1[8] = {
	0x01u, 0x64u, 0x2Au, 0xC8u, 0x83u, 0x80u, 0x4Du, 0x04u
};
static const uint8_t golden_sdm_page_2[8] = {
	0x02u, 0xFFu, 0xFFu, 0x55u, 0x83u, 0x80u, 0xFFu, 0x81u
};
static const uint8_t golden_sdm_page_3[8] = {
	0x03u, 0xFFu, 0xFFu, 0x55u, 0x83u, 0x80u, 0x7Bu, 0x81u
};
static const uint8_t golden_sdm_page_16[8] = {
	0x10u, 0x56u, 0x34u, 0x12u, 0xEFu, 0xCDu, 0xABu, 0x89u
};
static const uint8_t golden_sdm_page_22[8] = {
	0x16u, 0x17u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu
};

ZTEST(radiant_profile_sdm, test_golden_vectors)
{
	struct radiant_profile_sdm_default       d;
	struct radiant_profile_sdm_supplementary s;
	struct radiant_profile_sdm_summary       sum;
	struct radiant_profile_sdm_capabilities  caps;
	uint8_t                          body[8];

	memset(&d, 0, sizeof(d));
	d.time_frac_200 = 100u;
	d.time_s = 42u;
	d.distance_m = 200u;
	d.distance_frac_16 = 8u;
	d.speed_int_mps = 3u;
	d.speed_frac_256 = 128u;
	d.strides = 77u;
	d.latency_32 = 4u;
	zassert_equal(radiant_profile_sdm_encode_default(&d, body), 0, NULL);
	zassert_mem_equal(body, golden_sdm_page_1, sizeof(body), NULL);

	memset(&s, 0, sizeof(s));
	s.cadence_strides_min = 85u;
	s.cadence_frac_16 = 8u;
	s.speed_int_mps = 3u;
	s.speed_frac_256 = 128u;
	s.calories = 123u;
	s.status = radiant_profile_sdm_status(RADIANT_PROFILE_SDM_LOC_OTHER,
				      RADIANT_PROFILE_SDM_BATTERY_NEW,
				      RADIANT_PROFILE_SDM_HEALTH_OK,
				      RADIANT_PROFILE_SDM_USE_ACTIVE);
	zassert_equal(radiant_profile_sdm_encode_supplementary(RADIANT_PROFILE_SDM_PAGE_BASE, &s,
						       body),
		      0, NULL);
	zassert_mem_equal(body, golden_sdm_page_2, sizeof(body), NULL);
	zassert_equal(radiant_profile_sdm_encode_supplementary(
			      RADIANT_PROFILE_SDM_PAGE_CALORIES, &s, body),
		      0, NULL);
	zassert_mem_equal(body, golden_sdm_page_3, sizeof(body), NULL);

	sum.strides = 0x123456u;
	sum.distance_256 = 0x89ABCDEFu;
	zassert_equal(radiant_profile_sdm_encode_summary(&sum, body), 0, NULL);
	zassert_mem_equal(body, golden_sdm_page_16, sizeof(body), NULL);

	caps.flags = RADIANT_PROFILE_SDM_CAP_TIME | RADIANT_PROFILE_SDM_CAP_DISTANCE |
		     RADIANT_PROFILE_SDM_CAP_SPEED | RADIANT_PROFILE_SDM_CAP_CADENCE;
	zassert_equal(radiant_profile_sdm_encode_capabilities(&caps, body), 0, NULL);
	zassert_mem_equal(body, golden_sdm_page_22, sizeof(body), NULL);
}

ZTEST(radiant_profile_sdm, test_master_declines_null_arguments)
{
	struct radiant_profile_sdm     sdm;
	struct radiant_profile_sdm_cfg cfg;
	uint8_t                body[8];

	memset(&cfg, 0, sizeof(cfg));
	zassert_equal(radiant_profile_sdm_init(NULL, &cfg), -EINVAL, NULL);
	zassert_equal(radiant_profile_sdm_init(&sdm, NULL), -EINVAL, NULL);
	zassert_equal(radiant_profile_sdm_init(&sdm, &cfg), 0, NULL);
	zassert_equal(radiant_profile_sdm_next(NULL, body), RADIANT_PROFILE_SLOT_IDLE, NULL);
	zassert_equal(radiant_profile_sdm_next(&sdm, NULL), RADIANT_PROFILE_SLOT_IDLE, NULL);
	zassert_equal(radiant_profile_sdm_messages(NULL), 0u, NULL);
	zassert_equal(radiant_profile_sdm_encode_default(NULL, body), -EINVAL, NULL);
	zassert_equal(radiant_profile_sdm_decode_summary(NULL, NULL), -EINVAL, NULL);
}

ZTEST_SUITE(radiant_profile_sdm, NULL, NULL, NULL, NULL, NULL);
