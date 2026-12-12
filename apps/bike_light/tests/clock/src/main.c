/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/bike_light/src/light_clock.h.
 *
 * Covers: the first event ticks; timer ticks a period apart; a frame right
 * after a timer tick re-locks without a second tick; a frame after a missed
 * timer tick ticks; a timer expiry just after a frame does not tick twice;
 * clock wrap; a transmission counts the periods since the last one.
 */

#include <zephyr/ztest.h>

#include "light_clock.h"

#define P LIGHT_CLOCK_PERIOD_US

ZTEST(light_clock, test_first_and_periodic)
{
	struct light_clock c = {0};

	zassert_equal(light_clock_since(&c, 5u), 0u);
	zassert_true(light_clock_event(&c, 1000u, false));
	zassert_equal(light_clock_since(&c, 1500u), 500u);
	zassert_true(light_clock_event(&c, 1000u + P, false));
	zassert_true(light_clock_event(&c, 1000u + 2u * P, false));
}

ZTEST(light_clock, test_frame_relocks_without_a_second_tick)
{
	struct light_clock c = {0};

	zassert_true(light_clock_event(&c, 1000u, false));
	/* The timer ran 300 us early: the frame is the same message. */
	zassert_false(light_clock_event(&c, 1300u, true));
	zassert_equal(light_clock_since(&c, 1400u), 100u, "measured from the frame");
	/* A timer expiry just after the frame is that message too. */
	zassert_false(light_clock_event(&c, 1350u, false));
	zassert_equal(light_clock_since(&c, 1400u), 100u, "a timer does not re-lock");
}

ZTEST(light_clock, test_frame_after_a_gap_ticks)
{
	struct light_clock c = {0};

	zassert_true(light_clock_event(&c, 1000u, false));
	zassert_true(light_clock_event(&c, 1000u + P / 2u, true), "half a period on");
	zassert_true(light_clock_event(&c, 1000u + P / 2u + P, true));
}

ZTEST(light_clock, test_wrap)
{
	struct light_clock c = {0};

	zassert_true(light_clock_event(&c, 0xFFFFFF00u, false));
	zassert_false(light_clock_event(&c, 0x00000010u, true));
	zassert_equal(light_clock_since(&c, 0x00000020u), 0x10u);
	zassert_true(light_clock_event(&c, 0x00000010u + P, false));
}

ZTEST(light_clock, test_tx_counts_periods)
{
	struct light_clock c = {0};

	zassert_equal(light_clock_tx(&c, 1000u), 1u, "first");
	zassert_equal(light_clock_tx(&c, 1000u + P), 1u);
	/* An acknowledged message had no EVENT_TX: two periods. */
	zassert_equal(light_clock_tx(&c, 1000u + 3u * P + 900u), 2u);
	/* Event latency jitter: still one. */
	zassert_equal(light_clock_tx(&c, 1000u + 4u * P + 2000u), 1u);
	zassert_equal(light_clock_tx(&c, 1000u + 4u * P + 2100u), 1u, "never 0");
	zassert_equal(light_clock_tx(&c, 1000u + 400u * P), LIGHT_CLOCK_MAX_CATCHUP);
	zassert_equal(light_clock_tx(&c, 0xFFFFFFFFu), LIGHT_CLOCK_MAX_CATCHUP);
	zassert_equal(light_clock_tx(&c, 0xFFFFFFFFu + P), 1u, "across the wrap");
}

ZTEST_SUITE(light_clock, NULL, NULL, NULL, NULL, NULL);
