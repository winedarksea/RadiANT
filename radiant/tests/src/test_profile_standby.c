/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_standby.c: the standby beacon policy and declaration 17's
 * two bytes (docs/radiant-shifting.md sections 5.3 and 8).
 */
#include <zephyr/ztest.h>

#include <radiant/radiant_profile_standby.h>

ZTEST_SUITE(profile_standby, NULL, NULL, NULL, NULL, NULL);

ZTEST(profile_standby, test_awake_until_the_time_runs_out)
{
	struct radiant_profile_standby s;

	radiant_profile_standby_init(&s, 1800u, 30u, 1000u);
	zassert_equal(1800000u, radiant_profile_standby_due_ms(&s, 1000u));
	zassert_equal(0u, radiant_profile_standby_poll(&s, 1000u + 1799999u));
	zassert_equal(1u, radiant_profile_standby_due_ms(&s, 1000u + 1799999u));
	zassert_equal(30u, radiant_profile_standby_poll(&s, 1000u + 1800000u));
	zassert_true(s.standby);
	zassert_equal(30u, radiant_profile_standby_divisor(&s));
	/* Told once. */
	zassert_equal(0u, radiant_profile_standby_poll(&s, 1000u + 1900000u));
	zassert_equal(UINT32_MAX, radiant_profile_standby_due_ms(&s, 1000u + 1900000u));
}

ZTEST(profile_standby, test_an_input_wakes_and_every_input_restarts_the_time)
{
	struct radiant_profile_standby s;

	radiant_profile_standby_init(&s, 10u, 30u, 0u);
	zassert_equal(0u, radiant_profile_standby_on_input(&s, 9000u),
		      "awake already: nothing to set");
	zassert_equal(0u, radiant_profile_standby_poll(&s, 18999u));
	zassert_equal(30u, radiant_profile_standby_poll(&s, 19000u));
	zassert_equal(1u, radiant_profile_standby_on_input(&s, 50000u));
	zassert_false(s.standby);
	zassert_equal(1u, radiant_profile_standby_divisor(&s));
	zassert_equal(10000u, radiant_profile_standby_due_ms(&s, 50000u));
}

ZTEST(profile_standby, test_the_clock_may_wrap)
{
	struct radiant_profile_standby s;

	radiant_profile_standby_init(&s, 10u, 30u, UINT32_MAX - 4999u);
	zassert_equal(0u, radiant_profile_standby_poll(&s, 4999u));
	zassert_equal(30u, radiant_profile_standby_poll(&s, 5000u));
}

ZTEST(profile_standby, test_zero_time_or_no_divisor_never_sleeps)
{
	struct radiant_profile_standby s;

	radiant_profile_standby_init(&s, 0u, 30u, 0u);
	zassert_equal(UINT32_MAX, radiant_profile_standby_due_ms(&s, 0x7FFFFFFFu));
	zassert_equal(0u, radiant_profile_standby_poll(&s, 0x7FFFFFFFu));
	radiant_profile_standby_init(&s, 10u, 1u, 0u);
	zassert_equal(0u, radiant_profile_standby_poll(&s, 20000u));
	radiant_profile_standby_init(&s, 10u, 0u, 0u);
	zassert_equal(0u, radiant_profile_standby_poll(&s, 20000u));
}

ZTEST(profile_standby, test_declaration_bytes)
{
	zassert_equal(180u, radiant_profile_standby_awake_byte(
				    RADIANT_PROFILE_STANDBY_AWAKE_S));
	zassert_equal(3u, radiant_profile_standby_awake_byte(30u));
	zassert_equal(1u, radiant_profile_standby_awake_byte(1u), "rounds up");
	zassert_equal(0xFCu, radiant_profile_standby_awake_byte(2521u));
	zassert_equal(0xFCu, radiant_profile_standby_awake_byte(UINT32_MAX));

	zassert_equal(50u, radiant_profile_standby_beacon_byte(250u));
	zassert_equal(25u, radiant_profile_standby_beacon_byte(125u));
	zassert_equal(51u, radiant_profile_standby_beacon_byte(251u), "rounds up");
	zassert_equal(100u, radiant_profile_standby_beacon_byte(500u));
	zassert_equal(0u, radiant_profile_standby_beacon_byte(501u));
	zassert_equal(0u, radiant_profile_standby_beacon_byte(UINT32_MAX));
}

ZTEST(profile_standby, test_a_press_outlives_four_standby_beacons)
{
	zassert_equal(1000u, radiant_profile_standby_press_ms(50u));
	zassert_equal(2000u, radiant_profile_standby_press_ms(100u));
	zassert_equal(1000u, radiant_profile_standby_press_ms(25u), "the floor");
	zassert_equal(1000u, radiant_profile_standby_press_ms(0u), "none declared");
	zassert_equal(1000u, radiant_profile_standby_press_ms(101u), "reserved");
	zassert_equal(1000u, radiant_profile_standby_press_ms(0xFFu), "unknown");
}

/* The recommended divisor and the observer's period are one statement. */
ZTEST(profile_standby, test_the_observer_period_is_the_thinned_grid)
{
	zassert_equal(RADIANT_PROFILE_STANDBY_OBSERVER_PERIOD,
		      RADIANT_PROFILE_STANDBY_FAST_PERIOD * RADIANT_PROFILE_STANDBY_EVERY);
}
