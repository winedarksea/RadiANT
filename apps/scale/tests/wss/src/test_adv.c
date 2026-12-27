/* SPDX-License-Identifier: Apache-2.0 */
/*
 * When the scale advertises (apps/scale/src/scale_adv.h): awake, pairing or
 * holding a reading, and not otherwise.
 */
#include <zephyr/ztest.h>

#include "scale_adv.h"

#define HOLD_S 300u

ZTEST_SUITE(scale_adv, NULL, NULL, NULL, NULL, NULL);

ZTEST(scale_adv, test_an_idle_scale_is_silent_and_a_step_wakes_it)
{
	struct scale_adv a = { 0 };

	zassert_true(scale_adv_wanted(&a, true, false, 0u, HOLD_S), "boot");
	zassert_false(scale_adv_wanted(&a, false, false, 30000u, HOLD_S), "asleep");
	/* No reading was ever taken: time alone must not start it. */
	zassert_false(scale_adv_wanted(&a, false, false, 0xFFFFFFFFu, HOLD_S));
	zassert_true(scale_adv_wanted(&a, true, false, 40000u, HOLD_S), "stepped on");
}

/* The pairing window (120 s) outlasts the wake window (30 s), and `scale pair`
 * can open one while the scale sleeps. */
ZTEST(scale_adv, test_a_new_phone_can_find_a_sleeping_scale_while_the_window_is_open)
{
	struct scale_adv a = { 0 };

	zassert_true(scale_adv_wanted(&a, false, true, 119000u, HOLD_S));
	zassert_false(scale_adv_wanted(&a, false, false, 120000u, HOLD_S));
}

ZTEST(scale_adv, test_a_late_collector_finds_the_scale_until_the_reading_expires)
{
	/* The second one is taken just before the 32-bit uptime wraps. */
	static const uint32_t taken[] = { 5000u, 0xFFFFFF00u };

	for (unsigned int i = 0u; i < ARRAY_SIZE(taken); i++) {
		struct scale_adv a = { 0 };

		scale_adv_reading(&a, taken[i]);
		zassert_true(scale_adv_wanted(&a, false, false, taken[i], HOLD_S));
		zassert_true(scale_adv_wanted(&a, false, false, taken[i] + 299999u, HOLD_S));
		zassert_false(scale_adv_wanted(&a, false, false, taken[i] + 300000u, HOLD_S));
		/* And it stays expired when the uptime comes round again. */
		zassert_false(scale_adv_wanted(&a, false, false, taken[i], HOLD_S));
	}
}

ZTEST(scale_adv, test_a_cleared_reading_ends_it_and_a_new_one_starts_its_own_time)
{
	struct scale_adv a = { 0 };

	scale_adv_reading(&a, 1000u);
	scale_adv_clear(&a);
	zassert_false(scale_adv_wanted(&a, false, false, 2000u, HOLD_S));

	scale_adv_reading(&a, 1000u);
	scale_adv_reading(&a, 200000u);
	zassert_true(scale_adv_wanted(&a, false, false, 400000u, HOLD_S));
	zassert_false(scale_adv_wanted(&a, false, false, 500000u, HOLD_S));

	/* A hold of 0 keeps the reading, so the scale stays findable. */
	scale_adv_reading(&a, 0u);
	zassert_true(scale_adv_wanted(&a, false, false, 0x7FFFFFFFu, 0u));
}
