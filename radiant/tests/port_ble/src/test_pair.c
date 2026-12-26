/* SPDX-License-Identifier: Apache-2.0 */
/* The pairing button by itself (port/ble/ble_pair.h). */

#include <zephyr/ztest.h>

#include "ble_pair.h"

static uint32_t t;

/* Looks every 10 ms, for so long. */
static void run(uint32_t ms, bool down)
{
	for (uint32_t i = 0u; i < ms; i += 10u) {
		t += 10u;
		ble_pair_button(t, down);
	}
}

static void before(void *f)
{
	ARG_UNUSED(f);
	t = 0u;
	ble_pair_begin();
}

ZTEST_SUITE(ble_pair, NULL, NULL, before, NULL, NULL);

ZTEST(ble_pair, test_closed_without_a_hold)
{
	run(70000u, false);
	zassert_false(ble_pair_open());
	run(2900u, true);
	zassert_false(ble_pair_open());
	run(10u, false);
	run(2900u, true); /* the time starts again */
	zassert_false(ble_pair_open());
}

ZTEST(ble_pair, test_open_after_3_s_for_60_s)
{
	run(10u, false);
	run(3000u, true);
	zassert_false(ble_pair_open());
	run(10u, true);
	zassert_true(ble_pair_open());
	run(59990u, false);
	zassert_true(ble_pair_open());
	run(10u, false);
	zassert_false(ble_pair_open());
}

ZTEST(ble_pair, test_a_stuck_button)
{
	/* Down since the start: not until it was seen up. */
	run(10000u, true);
	zassert_false(ble_pair_open());
	run(10u, false);
	run(3010u, true);
	zassert_true(ble_pair_open());
	/* It stays down: one window, no second. */
	run(200000u, true);
	zassert_false(ble_pair_open());
}

ZTEST(ble_pair, test_a_second_hold_does_not_make_it_longer)
{
	run(10u, false);
	run(3010u, true);
	run(50000u, false);
	run(4000u, true);
	zassert_true(ble_pair_open());
	run(5990u, false);
	zassert_true(ble_pair_open());
	run(10u, false);
	zassert_false(ble_pair_open());
}

ZTEST(ble_pair, test_closed_by_a_pairing)
{
	run(10u, false);
	run(3010u, true);
	ble_pair_done();
	zassert_false(ble_pair_open());
	run(5000u, true); /* the same hold */
	zassert_false(ble_pair_open());
	run(10u, false);
	run(3010u, true);
	zassert_true(ble_pair_open());
}

ZTEST(ble_pair, test_the_clock_wraps)
{
	t = UINT32_MAX - 1000u;
	run(10u, false);
	run(3010u, true);
	zassert_true(ble_pair_open());
	ble_pair_begin();
	t = UINT32_MAX - 10000u;
	run(10u, false);
	run(3010u, true);
	run(59990u, false);
	zassert_true(ble_pair_open());
	run(10u, false);
	zassert_false(ble_pair_open());
}
