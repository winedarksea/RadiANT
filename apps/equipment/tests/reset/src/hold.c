/* SPDX-License-Identifier: Apache-2.0 */
/*
 * src/eq_hold.c: the 3, 7 and 10 s of the button, a stuck one, and the light.
 */
#include <zephyr/ztest.h>

#include "eq_hold.h"

#define LOOK 25

static struct eq_hold h;
static int64_t now;
static int n[EQ_HOLD_RESET + 1];
static int64_t at[EQ_HOLD_RESET + 1];

/* Look at the button for `ms`; what it gives, counted, and when. */
static void look(int64_t ms, bool down)
{
	for (int64_t end = now + ms; now < end; now += LOOK) {
		enum eq_hold_do d = eq_hold_step(&h, now, down);

		n[d]++;
		at[d] = now;
	}
}

static void before(void *f)
{
	ARG_UNUSED(f);
	eq_hold_init(&h);
	now = 5000;
	memset(n, 0, sizeof(n));
}

ZTEST_SUITE(eq_hold, NULL, NULL, before, NULL, NULL);

ZTEST(eq_hold, test_stages)
{
	int64_t t0;

	look(1000, false);
	t0 = now;
	look(9900, true);
	zassert_equal(n[EQ_HOLD_PAIR], 1);
	zassert_equal(at[EQ_HOLD_PAIR] - t0, EQ_HOLD_PAIR_MS);
	zassert_equal(n[EQ_HOLD_WARN], 1);
	zassert_equal(at[EQ_HOLD_WARN] - t0, EQ_HOLD_WARN_MS);
	zassert_equal(n[EQ_HOLD_RESET], 0, "not before 10 s");
	look(200, true);
	zassert_equal(n[EQ_HOLD_RESET], 1);
	zassert_equal(at[EQ_HOLD_RESET] - t0, EQ_HOLD_RESET_MS);
	/* held for ever after: once */
	look(60000, true);
	zassert_equal(n[EQ_HOLD_RESET], 1);
	zassert_equal(n[EQ_HOLD_PAIR], 1);
	look(100, false);
	zassert_equal(n[EQ_HOLD_LET_GO], 0);
	/* a fresh press counts from its own start */
	look(9900, true);
	zassert_equal(n[EQ_HOLD_RESET], 1);
}

ZTEST(eq_hold, test_let_go)
{
	look(100, false);
	look(2900, true);               /* too short for anything */
	look(100, false);
	zassert_equal(n[EQ_HOLD_PAIR], 0);
	look(5000, true);               /* pairs, and goes on doing so */
	look(100, false);
	zassert_equal(n[EQ_HOLD_PAIR], 1);
	zassert_equal(n[EQ_HOLD_WARN], 0);
	zassert_equal(n[EQ_HOLD_LET_GO], 0);
	look(9500, true);               /* warned, and let go */
	look(5000, false);
	zassert_equal(n[EQ_HOLD_WARN], 1);
	zassert_equal(n[EQ_HOLD_LET_GO], 1);
	zassert_equal(n[EQ_HOLD_RESET], 0);
	/* two presses do not add up */
	for (int i = 0; i < 5; i++) {
		look(9500, true);
		look(LOOK, false);
	}
	zassert_equal(n[EQ_HOLD_RESET], 0);
}

/* Down at power-on, for ever or for 30 s: nothing, until a press of its own. */
ZTEST(eq_hold, test_stuck_at_power_on)
{
	look(3600000, true);
	zassert_equal(n[EQ_HOLD_NOTHING], 3600000 / LOOK);
	look(100, false);
	look(9900, true);
	zassert_equal(n[EQ_HOLD_PAIR], 1);
	zassert_equal(n[EQ_HOLD_RESET], 0);
	look(200, true);
	zassert_equal(n[EQ_HOLD_RESET], 1);
}

/* Nobody looked for a while: the button may have been up. */
ZTEST(eq_hold, test_a_gap_starts_again)
{
	look(100, false);
	look(8000, true);
	zassert_equal(n[EQ_HOLD_WARN], 1);
	now += EQ_HOLD_GAP_MS + 1;
	look(9900, true);
	zassert_equal(n[EQ_HOLD_LET_GO], 1, "the warning ends");
	zassert_equal(n[EQ_HOLD_RESET], 0);
	look(200, true);
	zassert_equal(n[EQ_HOLD_RESET], 1);
	zassert_equal(n[EQ_HOLD_PAIR], 1, "once a hold");
	look(100, false);
	look(3100, true);
	zassert_equal(n[EQ_HOLD_PAIR], 2, "a new one pairs again");
}

/* The patterns are apart: how often the light comes on in 3 s, and how long it
 * is on. */
ZTEST(eq_hold, test_light)
{
	static const struct {
		enum eq_light l;
		int ons;
		int on_ms;
	} want[] = {
		{ EQ_LIGHT_OFF, 0, 0 },      { EQ_LIGHT_REMOTE, 3, 1500 },
		{ EQ_LIGHT_APP, 6, 600 },    { EQ_LIGHT_WARN, 6, 2400 },
		{ EQ_LIGHT_CLEARED, 2, 2500 }, { EQ_LIGHT_FAILED, 15, 1500 },
	};

	for (size_t i = 0; i < ARRAY_SIZE(want); i++) {
		int ons = 0;
		int on_ms = 0;
		bool was = false;
		bool over;

		for (int t = 0; t < 3000; t++) {
			bool on = eq_light_on(want[i].l, t, &over);

			zassert_false(over);
			ons += on && !was ? 1 : 0;
			on_ms += on ? 1 : 0;
			was = on;
		}
		zassert_equal(ons, want[i].ons, "%d: %d", want[i].l, ons);
		zassert_equal(on_ms, want[i].on_ms, "%d: %d", want[i].l, on_ms);
		(void)eq_light_on(want[i].l, 10000, &over);
		zassert_equal(over, want[i].l == EQ_LIGHT_CLEARED ||
					    want[i].l == EQ_LIGHT_FAILED);
	}
}
