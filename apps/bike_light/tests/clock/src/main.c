/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/bike_light/src/light_clock.h.
 *
 * Covers: timer ticks a period apart; a frame right
 * after a timer tick re-locks without a second tick; a frame after a missed
 * timer tick ticks; a timer expiry just after a frame does not tick twice;
 * clock wrap; a transmission counts the periods since the last one; a late event
 * does not move the boundary, and one on another grid leaves a rest.
 */

#include <zephyr/ztest.h>

#include "light_clock.h"

#define P LIGHT_CLOCK_PERIOD_US

static uint32_t rest;

ZTEST(light_clock, test_first_and_periodic)
{
	struct light_clock c = {0};

	zassert_equal(light_clock_since(&c, 5u), 5u);
	zassert_equal(light_clock_event(&c, 1000u, &rest), 0u);
	zassert_equal(rest, 1000u, "the pattern runs from the clock's 0");
	zassert_equal(light_clock_since(&c, 1500u), 500u);
	zassert_true(light_clock_timer(&c, 1000u + P));
	zassert_true(light_clock_timer(&c, 1000u + 2u * P));
}

ZTEST(light_clock, test_frame_relocks_without_a_second_tick)
{
	struct light_clock c = {0};

	(void)light_clock_event(&c, 1000u, &rest);
	/* The timer ran 20 us early: the frame is the same message. */
	zassert_true(light_clock_timer(&c, 980u + P));
	zassert_equal(light_clock_event(&c, 1000u + P, &rest), 0u);
	zassert_equal(rest, 0u);
	zassert_equal(light_clock_since(&c, 1100u + P), 100u, "measured from the frame");
	/* A timer expiry just after the frame is that message too. */
	zassert_false(light_clock_timer(&c, 1050u + P));
	zassert_equal(light_clock_since(&c, 1100u + P), 100u, "a timer does not re-lock");
	/* A frame that comes before the timer. */
	zassert_equal(light_clock_event(&c, 990u + 2u * P, &rest), 1u);
	zassert_equal(light_clock_since(&c, 990u + 2u * P), 0u);
}

ZTEST(light_clock, test_a_late_event_does_not_move_the_boundary)
{
	struct light_clock c = {0};

	(void)light_clock_event(&c, 1000u, &rest);
	zassert_equal(light_clock_event(&c, 6000u + P, &rest), 1u);
	zassert_equal(rest, 0u);
	zassert_equal(light_clock_since(&c, 6000u + P), 5000u - LIGHT_CLOCK_DRIFT_US);
	zassert_equal(light_clock_event(&c, 1000u + 2u * P, &rest), 1u);
	zassert_equal(light_clock_since(&c, 1000u + 2u * P), 0u, "on time again");
	/* So does a late timer. */
	zassert_true(light_clock_timer(&c, 4000u + 3u * P));
	zassert_equal(light_clock_since(&c, 4000u + 3u * P), 3000u);
	/* Two crystals drift: after 8 periods unheard, 200 us are taken. */
	for (uint32_t k = 4u; k < 11u; k++) {
		zassert_true(light_clock_timer(&c, 1000u + k * P));
	}
	zassert_equal(light_clock_event(&c, 1500u + 10u * P, &rest), 0u);
	zassert_equal(light_clock_since(&c, 1500u + 10u * P), 500u - 8u * LIGHT_CLOCK_DRIFT_US);
}

ZTEST(light_clock, test_another_grid_leaves_a_rest)
{
	struct light_clock c = {0};

	(void)light_clock_event(&c, 1000u, &rest);
	/* Known: any difference. The first event is 3 ms late, the next tells. */
	light_clock_new_grid(&c);
	zassert_equal(light_clock_event(&c, 1000u + P + 8000u, &rest), 1u);
	zassert_equal(rest, 8000u);
	zassert_equal(light_clock_since(&c, 1000u + P + 8000u), 0u);
	zassert_equal(light_clock_event(&c, 1000u + 2u * P + 5000u, &rest), 0u);
	zassert_equal(rest, P - 3000u, "3 ms early: the pattern does not jump");
	zassert_equal(light_clock_event(&c, 1000u + 3u * P + 5000u, &rest), 1u);
	zassert_equal(rest, 0u);
	/* Not known: the second event says so. */
	zassert_equal(light_clock_event(&c, 1000u + 4u * P + 5000u + P / 2u, &rest), 1u);
	zassert_equal(rest, 0u);
	zassert_equal(light_clock_event(&c, 1000u + 5u * P + 5000u + P / 2u, &rest), 1u);
	zassert_equal(rest, P / 2u - LIGHT_CLOCK_DRIFT_US);
	zassert_equal(light_clock_since(&c, 1000u + 5u * P + 5000u + P / 2u), 0u);
}

ZTEST(light_clock, test_wrap)
{
	struct light_clock c = {0};

	(void)light_clock_event(&c, 0xFFFFFFF0u, &rest);
	zassert_equal(light_clock_event(&c, 0x00000005u, &rest), 0u);
	zassert_equal(light_clock_since(&c, 0x00000020u), 0x30u);
	zassert_true(light_clock_timer(&c, 0x00000010u + P));
	zassert_equal(light_clock_event(&c, 0xFFFFFFF0u + 2u * P, &rest), 1u);
	/* Before the last boundary: no ticks, not 2^32 of them. */
	light_clock_new_grid(&c);
	zassert_equal(light_clock_event(&c, 0xFFFFFFF0u + 2u * P - 900u, &rest), 0u);
	zassert_equal(rest, 0u);
	zassert_equal(rest, 0u);
}

ZTEST(light_clock, test_tx_counts_periods)
{
	struct light_clock c = {0};

	for (uint32_t k = 0u; k <= LIGHT_CLOCK_SETTLE; k++) {
		(void)light_clock_event(&c, 1000u + (k - LIGHT_CLOCK_SETTLE) * P, &rest);
	}
	zassert_equal(light_clock_event(&c, 1000u + P, &rest), 1u);
	/* An acknowledged message had no EVENT_TX: two periods. */
	zassert_equal(light_clock_event(&c, 1000u + 3u * P + 900u, &rest), 2u);
	zassert_equal(light_clock_event(&c, 1000u + 4u * P + 2000u, &rest), 1u);
	/* Two thirds of a period late, then on time: not three. */
	zassert_equal(light_clock_event(&c, 1000u + 5u * P + 85000u, &rest), 1u);
	zassert_equal(rest, 0u);
	zassert_equal(light_clock_event(&c, 1000u + 6u * P, &rest), 1u);
	zassert_equal(light_clock_event(&c, 1000u + 7u * P, &rest), 1u);
	/* A long silence, then another grid: the pattern runs on by the rest of it. */
	light_clock_new_grid(&c);
	zassert_equal(light_clock_event(&c, 1000u + 400u * P, &rest), LIGHT_CLOCK_MAX_CATCHUP);
	zassert_equal(rest, (393u - LIGHT_CLOCK_MAX_CATCHUP) * P);
	zassert_equal(light_clock_event(&c, 1000u + 401u * P, &rest), 1u);
	zassert_equal(rest, 0u);
}

ZTEST_SUITE(light_clock, NULL, NULL, NULL, NULL, NULL);
