/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * src/hrm_rd_metrics.c: a reading in physical units to the RD profile's
 * wire scale.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "hrm_rd_metrics.h"

static struct rd_sensor_reading easy_run(void)
{
	struct rd_sensor_reading r;

	memset(&r, 0, sizeof(r));
	r.cadence_x100 = 9000u;      /* 90 strides/min = 3 steps/s */
	r.gct_ms = 240u;
	r.vert_osc_x10_mm = 900u;    /* 90 mm */
	r.stance_x100 = 3500u;       /* 35 % */
	r.balance_x100 = 5000u;      /* 50 % */
	return r;
}

ZTEST(hrm_rd_metrics, test_wire_scales)
{
	struct rd_sensor_reading r = easy_run();
	struct radiant_profile_rd_metrics m;

	hrm_rd_metrics_from_reading(&r, RADIANT_PROFILE_RD_SPEED_INVALID, &m);
	zassert_equal(m.cadence_32, 90u * 32u);
	zassert_equal(m.gct_ms, 240u);
	zassert_equal(m.vert_osc_quarter_mm, 90u * 4u);
	zassert_equal(m.stance_quarter, 35u * 4u);
	zassert_equal(m.balance_32, 50u * 32u);
	zassert_false(m.walking);
	zassert_equal(m.step_count, 0u);
}

ZTEST(hrm_rd_metrics, test_step_length_from_leader_speed)
{
	struct rd_sensor_reading r = easy_run();
	struct radiant_profile_rd_metrics m;

	/* 3 m/s at 3 steps/s: one metre a step, and 90 mm of 1000 mm is a
	 * 9 % vertical ratio. */
	hrm_rd_metrics_from_reading(&r, 3u * 256u, &m);
	zassert_equal(m.step_length_mm, 1000u);
	zassert_equal(m.vert_ratio_32, 9u * 32u);

	/* 2.5 m/s: 833 mm, 10.8 % -> 345/32. */
	hrm_rd_metrics_from_reading(&r, 2u * 256u + 128u, &m);
	zassert_equal(m.step_length_mm, 833u);
	zassert_equal(m.vert_ratio_32, 900u * 320u / 833u);
}

ZTEST(hrm_rd_metrics, test_no_speed_uses_nominal_step)
{
	struct rd_sensor_reading r = easy_run();
	struct radiant_profile_rd_metrics m;

	hrm_rd_metrics_from_reading(&r, RADIANT_PROFILE_RD_SPEED_INVALID, &m);
	zassert_equal(m.step_length_mm, HRM_RD_NOMINAL_STEP_MM);
	zassert_equal(m.vert_ratio_32, 9u * 32u);
}

ZTEST(hrm_rd_metrics, test_source_values_win)
{
	struct rd_sensor_reading r = easy_run();
	struct radiant_profile_rd_metrics m;

	r.step_length_mm = 1200u;
	r.vert_ratio_x100 = 750u; /* 7.5 % */
	hrm_rd_metrics_from_reading(&r, 3u * 256u, &m);
	zassert_equal(m.step_length_mm, 1200u);
	zassert_equal(m.vert_ratio_32, 240u);
}

ZTEST(hrm_rd_metrics, test_no_motion_is_all_invalid)
{
	struct rd_sensor_reading r;
	struct radiant_profile_rd_metrics m;

	memset(&r, 0, sizeof(r));
	hrm_rd_metrics_from_reading(&r, 3u * 256u, &m);
	zassert_equal(m.cadence_32, RADIANT_PROFILE_RD_INVALID_CADENCE);
	zassert_equal(m.gct_ms, RADIANT_PROFILE_RD_INVALID_GCT);
	zassert_equal(m.step_length_mm, 0u);
	zassert_equal(m.vert_ratio_32, 0u);
}

ZTEST(hrm_rd_metrics, test_clamps)
{
	struct rd_sensor_reading r = easy_run();
	struct radiant_profile_rd_metrics m;

	r.cadence_x100 = 65535u;
	r.gct_ms = 5000u;
	r.vert_osc_x10_mm = 65535u;
	r.stance_x100 = 20000u;
	r.balance_x100 = 20000u;
	hrm_rd_metrics_from_reading(&r, RADIANT_PROFILE_RD_SPEED_INVALID, &m);
	zassert_equal(m.cadence_32, RADIANT_PROFILE_RD_CADENCE_MAX);
	zassert_equal(m.gct_ms, RADIANT_PROFILE_RD_GCT_MAX);
	zassert_equal(m.vert_osc_quarter_mm, RADIANT_PROFILE_RD_VERT_OSC_MAX);
	zassert_equal(m.stance_quarter, 400u);
	zassert_equal(m.balance_32, 3200u);
	zassert_equal(m.vert_ratio_32, 3200u);

	/* A crawl at top speed: step length clamps to the 13-bit field. */
	r = easy_run();
	r.cadence_x100 = 100u;
	hrm_rd_metrics_from_reading(&r, 14u * 256u, &m);
	zassert_equal(m.step_length_mm, RADIANT_PROFILE_RD_STEP_LEN_MAX);
}

ZTEST(hrm_rd_metrics, test_steps_over_a_minute)
{
	struct hrm_rd_steps s;
	uint32_t total = 0u;

	memset(&s, 0, sizeof(s));
	zassert_equal(hrm_rd_steps_advance(&s, 9000u, 0u), 0u);
	/* 90 strides/min is 180 steps/min, in 100 ms ticks: the fraction
	 * carries, nothing is lost to rounding. */
	for (uint32_t t = 100u; t <= 60000u; t += 100u) {
		total += hrm_rd_steps_advance(&s, 9000u, t);
	}
	zassert_equal(total, 180u);
}

ZTEST(hrm_rd_metrics, test_steps_survive_clock_wrap)
{
	struct hrm_rd_steps s;
	uint32_t total = 0u;
	uint32_t t = UINT32_MAX - 499u;

	memset(&s, 0, sizeof(s));
	(void)hrm_rd_steps_advance(&s, 9000u, t);
	for (int i = 0; i < 10; i++) {
		t += 1000u;
		total += hrm_rd_steps_advance(&s, 9000u, t);
	}
	zassert_equal(total, 30u);
}

ZTEST_SUITE(hrm_rd_metrics, NULL, NULL, NULL, NULL, NULL);
