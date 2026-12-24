/* SPDX-License-Identifier: Apache-2.0 */
/*
 * src/eq_button.c on an emulated button and light: what a hold and a short press
 * open and close, in a gear changer that groups by buttons and in a kind that does
 * not (docs/radiant-dual-radio.md 5.5, owner rulings 114 and 118).
 */
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "eq_app.h"
#include "eq_kind.h"

static const struct gpio_dt_spec btn = GPIO_DT_SPEC_GET(DT_ALIAS(sw0), gpios);
static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
static int resets;

int eq_reset_run(bool resume)
{
	ARG_UNUSED(resume);
	resets++;
	(void)eq_lock();
	radiant_act_close_window(&eq_lock()->core, eq_now());
	eq_unlock();
	eq_unlock();
	eq_button_show_reset(0);
	return 0;
}

static void down(bool on)
{
	zassert_ok(gpio_emul_input_set(btn.port, btn.pin, on ? 1 : 0));
}

static void hold(int32_t ms)
{
	down(true);
	k_msleep(ms);
	down(false);
	k_msleep(100);
}

static uint8_t window(void)
{
	uint8_t w = eq_lock()->core.window;

	eq_unlock();
	return w;
}

static bool grouping(void)
{
	return eq_kind.pairing != NULL && eq_kind.pairing();
}

/* How often the light comes on in 3 s. */
static int blinks(void)
{
	bool was = true;
	int n = 0;

	for (int64_t end = k_uptime_get() + 3000; k_uptime_get() < end;) {
		bool on = gpio_emul_output_get(led.port, led.pin) > 0;

		n += on && !was ? 1 : 0;
		was = on;
		k_msleep(10);
	}
	return n;
}

/* What the short press opens: a grouping in the rear, a window in the others. */
static void second_open(void)
{
#if defined(CONFIG_EQUIPMENT_SHIFTING_REAR)
	zassert_true(grouping());
	zassert_equal(window(), RADIANT_ACT_WINDOW_CLOSED);
#else
	zassert_equal(window(), RADIANT_ACT_WINDOW_APP);
#endif
	zassert_within(blinks(), 6, 1, "a double blink a second");
}

static void all_closed(void)
{
	zassert_false(grouping());
	zassert_equal(window(), RADIANT_ACT_WINDOW_CLOSED);
	zassert_equal(blinks(), 0);
}

void *kind_setup(void);         /* main.c */

static void *setup(void)
{
	(void)kind_setup();
	eq_button_start();
	down(false);
	k_msleep(1000);
	return NULL;
}

static void after(void *f)
{
	ARG_UNUSED(f);
	down(false);
	if (grouping()) {
		(void)eq_kind.second(false);
	}
	radiant_act_close_window(&eq_lock()->core, eq_now());
	eq_unlock();
	k_msleep(15000);        /* a clean-up, and a light that ends */
	resets = 0;
}

ZTEST_SUITE(eq_button, NULL, setup, NULL, after, NULL);

/* 3 s: the window for a remote, in every kind. */
ZTEST(eq_button, test_hold_is_for_a_remote)
{
	int n;

	down(true);
	k_msleep(2900);
	zassert_equal(window(), RADIANT_ACT_WINDOW_CLOSED);
	k_msleep(200);
	zassert_equal(window(), RADIANT_ACT_WINDOW_REMOTE);
	zassert_false(grouping());
	down(false);
	k_msleep(100);
	zassert_equal(window(), RADIANT_ACT_WINDOW_REMOTE);
	n = blinks();
	zassert_within(n, 3, 1, "a slow blink (%d)", n);
}

/* A short press takes that window to the second one, another closes it. With
 * nothing open it does nothing. */
ZTEST(eq_button, test_short_presses)
{
	hold(200);
	all_closed();
	hold(3200);
	zassert_equal(window(), RADIANT_ACT_WINDOW_REMOTE);
	hold(200);
	second_open();
	hold(200);
	all_closed();
	hold(200);
	all_closed();
	/* and round again */
	hold(3200);
	zassert_equal(window(), RADIANT_ACT_WINDOW_REMOTE);
	hold(1500);
	zassert_equal(window(), RADIANT_ACT_WINDOW_REMOTE, "no short press");
	hold(200);
	second_open();
}

#if defined(CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR)
/* What `eq gear pair` and `eq pair app` do, without the button: the window for a remote
 * that was open is closed (a grouping beside it failed 2 of 3 times, bench 2026-12-23). */
ZTEST(eq_button, test_the_second_closes_the_window_itself)
{
	zassert_ok(radiant_act_open_window(&eq_lock()->core, eq_now(), RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	eq_unlock();
	zassert_ok(eq_kind.second(true));
	second_open();
}
#endif

/* The hold wins over the second window, and its 7 s close what it opened. */
ZTEST(eq_button, test_hold_replaces_the_second)
{
	hold(3200);
	hold(200);
	second_open();
	down(true);
	k_msleep(3200);
	zassert_equal(window(), RADIANT_ACT_WINDOW_REMOTE);
	zassert_false(grouping());
	k_msleep(4000);
	zassert_equal(window(), RADIANT_ACT_WINDOW_CLOSED);
	down(false);
	k_msleep(100);
	all_closed();
	zassert_equal(resets, 0);
}

/* A window for a remote that was open before the hold outlives its 7 s. */
ZTEST(eq_button, test_an_older_window_goes_on)
{
	hold(3200);
	hold(8000);
	zassert_equal(window(), RADIANT_ACT_WINDOW_REMOTE);
	zassert_equal(resets, 0);
}

ZTEST(eq_button, test_fifteen_seconds)
{
	down(true);
	k_msleep(14900);
	zassert_equal(resets, 0);
	k_msleep(200);
	zassert_equal(resets, 1);
	down(false);
	k_msleep(100);
	zassert_equal(window(), RADIANT_ACT_WINDOW_CLOSED);
	hold(200);
	zassert_equal(window(), RADIANT_ACT_WINDOW_CLOSED);
	zassert_equal(resets, 1);
}
