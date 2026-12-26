/* SPDX-License-Identifier: Apache-2.0 */
/* The pairing button and its light by themselves (port/ble/ble_pair.h). */

#include <zephyr/ztest.h>

#include "ble_pair.h"
#include "eq_hold.h"
#include "peer.h"

static uint32_t t;
static unsigned int erases;

/* Looks every 10 ms, for so long. */
static void run(uint32_t ms, bool down)
{
	for (uint32_t i = 0u; i < ms; i += 10u) {
		t += 10u;
		erases += ble_pair_button(t, down);
	}
}

/* The same, and the light: a character for each 50 ms, # when it was on. */
static const char *light(uint32_t ms, bool down)
{
	static char seen[101];
	uint32_t n = 0u;

	for (; n < ms / 50u && n < sizeof(seen) - 1u; n++) {
		seen[n] = ble_pair_light(t) ? '#' : '.';
		for (uint32_t i = 0u; i < 50u; i += 10u) {
			zassert_equal(ble_pair_light(t), seen[n] == '#', "at %u ms", n * 50u + i);
			run(10u, down);
		}
	}
	seen[n] = '\0';
	return seen;
}

#define DOUBLE_BLINK "##...##............."
#define WARNING "########..########.."
#define DARK "...................."
#define LONG_FLASH "##############################"

static void before(void *f)
{
	ARG_UNUSED(f);
	t = 0u;
	erases = 0u;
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

ZTEST(ble_pair, test_15_s_erase_once)
{
	run(10u, false);
	run(15000u, true);
	zassert_equal(erases, 0u);
	run(10u, true);
	zassert_equal(erases, 1u);
	zassert_false(ble_pair_open());
	run(100000u, true); /* and no window, however long it stays down */
	zassert_equal(erases, 1u);
	zassert_false(ble_pair_open());
	run(10u, false);
	run(15010u, true);
	zassert_equal(erases, 2u);
}

ZTEST(ble_pair, test_let_go_before_15_s)
{
	run(10u, false);
	run(14990u, true);
	run(10u, false);
	run(14990u, true); /* the time starts again */
	run(70000u, false);
	zassert_equal(erases, 0u);
	/* Down since the start: not until it was seen up. */
	ble_pair_begin();
	run(40000u, true);
	zassert_equal(erases, 0u);
}

ZTEST(ble_pair, test_7_s_close_what_the_hold_opened)
{
	run(10u, false);
	run(7000u, true);
	zassert_true(ble_pair_open());
	run(10u, true);
	zassert_false(ble_pair_open());
	run(3000u, false);
	zassert_false(ble_pair_open());

	/* A window from before goes on, to its own end. */
	run(3010u, true);
	run(10u, false);
	run(9000u, true);
	zassert_true(ble_pair_open());
	run(50980u, false);
	zassert_true(ble_pair_open());
	run(10u, false);
	zassert_false(ble_pair_open());

	/* But an erase closes that one too. */
	run(3010u, true);
	run(10u, false);
	run(15010u, true);
	zassert_equal(erases, 1u);
	zassert_false(ble_pair_open());
}

ZTEST(ble_pair, test_light_of_a_window)
{
	run(10u, false);
	zassert_str_equal(light(1000u, false), DARK);
	run(1010u, true);
	zassert_str_equal(light(1000u, true), DARK);
	run(1000u, true);
	for (int i = 0; i < 3; i++) {
		zassert_true(ble_pair_open());
		zassert_str_equal(light(1000u, i == 0), DOUBLE_BLINK, "%d", i);
	}
	ble_pair_done();
	zassert_str_equal(light(1000u, false), DARK);
}

ZTEST(ble_pair, test_light_of_a_long_hold)
{
	run(10u, false);
	run(7010u, true);
	for (int i = 0; i < 7; i++) {
		zassert_str_equal(light(1000u, true), WARNING, "%d", i);
	}
	run(990u, true);
	zassert_equal(erases, 0u);
	run(10u, true);
	zassert_equal(erases, 1u);
	/* Dark until it is done, also while the button stays down. */
	zassert_str_equal(light(1000u, true), DARK);
	ble_pair_erased(t, true);
	zassert_str_equal(light(1500u, true), LONG_FLASH);
	zassert_str_equal(light(500u, false), "..........");
	zassert_str_equal(light(1500u, false), LONG_FLASH);
	zassert_str_equal(light(1000u, false), DARK);

	ble_pair_erased(t, false);
	for (int i = 0; i < 3; i++) {
		zassert_str_equal(light(1000u, false), "##..##..##..##..##..", "%d", i);
	}
	zassert_str_equal(light(1000u, false), DARK);

	/* Let go during the warning: dark at once, or what the window shows. */
	run(9000u, true);
	run(10u, false);
	zassert_str_equal(light(1000u, false), DARK);
	run(3010u, true);
	run(10u, false);
	run(9000u, true);
	zassert_true(ble_pair_open());
	run(10u, false);
	run(980u, false); /* 13 s after it opened */
	zassert_str_equal(light(1000u, false), DOUBLE_BLINK);
}

/* The same button as every component's (apps/common/eq_hold.h). */
ZTEST(ble_pair, test_like_the_components)
{
	struct eq_hold h;
	unsigned int pairs = 0u, warns = 0u, resets = 0u;
	int64_t now = 5000;

	eq_hold_init(&h, EQ_HOLD_TIMES_COMPONENT);
	for (unsigned int i = 0u; i < 3000u; i++) {
		bool down = (i & 1u) != 0u || i == 0u; /* down at the start */
		int64_t until = now + peer_random() % (down ? 18000u : 300u);

		do {
			enum eq_hold_do what = eq_hold_step(&h, now, down);

			zassert_equal(ble_pair_button((uint32_t)now, down), what == EQ_HOLD_RESET,
				      "round %u", i);
			if (!down) {
				ble_pair_done();
			}
			zassert_equal(ble_pair_open(), h.stage == EQ_HOLD_PAIR, "round %u", i);
			pairs += what == EQ_HOLD_PAIR;
			warns += what == EQ_HOLD_WARN;
			resets += what == EQ_HOLD_RESET;
			now += 1 + peer_random() % 330u;
		} while (now < until);
	}
	zassert_true(pairs > warns && warns > resets && resets > 100u, "%u %u %u", pairs, warns,
		     resets);
}
