/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/bike_light/src/light_button.h,
 * light_last.h, light_batt.h and light_wake.h.
 */

#include <zephyr/ztest.h>

#include "light_batt.h"
#include "light_button.h"
#include "light_config.h"
#include "light_last.h"
#include "light_wake.h"

#define LOOK 10u

static struct light_button b;
static uint32_t now;
static unsigned int presses;
static unsigned int holds;
static uint32_t event_at;
static bool wake;

/* The pin at `down` for `ms`, a look every LOOK ms. */
static void pin(bool down, uint32_t ms)
{
	for (uint32_t t = 0u; t < ms; t += LOOK) {
		enum light_button_event e = light_button_look(&b, now, down);

		wake = wake || light_wake_pressed(&b, e);
		if (e != LIGHT_BUTTON_NOTHING) {
			event_at = now;
			presses += e == LIGHT_BUTTON_PRESS ? 1u : 0u;
			holds += e == LIGHT_BUTTON_HOLD ? 1u : 0u;
		}
		now += LOOK;
	}
}

static void start(uint32_t at)
{
	now = at;
	presses = 0u;
	holds = 0u;
	light_button_init(&b, now);
}

static void before(void *f)
{
	ARG_UNUSED(f);
	start(0u);
}

ZTEST(light_button, test_press_on_release)
{
	pin(false, 100u);
	pin(true, 300u);
	zassert_equal(presses, 0u, "not before the release");
	pin(false, 100u);
	zassert_equal(presses, 1u);
	pin(true, 1990u);
	pin(false, 100u);
	zassert_equal(presses, 2u, "just short of a hold");
	zassert_equal(holds, 0u);
}

ZTEST(light_button, test_hold_once_while_down)
{
	uint32_t down_at;

	pin(false, 100u);
	down_at = now;
	pin(true, 10000u);
	zassert_equal(holds, 1u);
	zassert_equal(event_at - down_at, LIGHT_BUTTON_HOLD_MS);
	zassert_false(light_button_is_up(&b));
	pin(false, 20u);
	zassert_false(light_button_is_up(&b), "not debounced yet");
	pin(false, 100u);
	zassert_true(light_button_is_up(&b));
	zassert_equal(presses, 0u, "the release of a hold is nothing");
	pin(true, 100u);
	pin(false, 100u);
	zassert_equal(presses, 1u);
}

ZTEST(light_button, test_down_at_start_is_ignored)
{
	pin(true, 5000u);
	zassert_equal(presses + holds, 0u);
	pin(false, 100u);
	zassert_equal(presses + holds, 0u, "the press that woke the light");
	pin(true, 100u);
	pin(false, 100u);
	zassert_equal(presses, 1u);
}

ZTEST(light_button, test_bounce)
{
	pin(false, 100u);
	for (int i = 0; i < 20; i++) {
		pin(true, 20u);
		pin(false, 20u);
	}
	pin(false, 100u);
	zassert_equal(presses + holds, 0u, "never 30 ms the same");
	/* Bounces at both ends are one press, a bounce inside a hold does
	 * not start its time again. */
	pin(true, 10u);
	pin(false, 10u);
	pin(true, 200u);
	pin(false, 10u);
	pin(true, 10u);
	pin(false, 100u);
	zassert_equal(presses, 1u);
	pin(true, 1000u);
	pin(false, 10u);
	pin(true, 1100u);
	zassert_equal(holds, 1u);
}

ZTEST(light_button, test_clock_wrap)
{
	start(UINT32_MAX - 1105u);
	pin(false, 100u);
	pin(true, 2100u);
	zassert_equal(holds, 1u);
	zassert_equal(presses, 0u);
}

static void check_list(const uint8_t *list, size_t n, const uint8_t *want, size_t want_n)
{
	uint8_t m = list[0];

	zassert_equal(n, want_n, "%zu modes", n);
	for (size_t i = 0u; i < n; i++) {
		zassert_equal(list[i], want[i], "mode %u", list[i]);
	}
	for (size_t i = 1u; i <= n; i++) {
		m = light_button_next(list, (uint8_t)n, m, m);
		zassert_equal(m, want[i % n]);
	}
}

ZTEST(light_button, test_next_mode)
{
	/* The default lists: the ports', and the Zephyr light's with and
	 * without dimming (CMakeLists.txt reads those from its Kconfig). */
	static const uint8_t port[] = {LIGHT_BUTTON_MODES};
	static const uint8_t dim[] = {KCONFIG_BUTTON_MODES_DIM};
	static const uint8_t plain[] = {KCONFIG_BUTTON_MODES};
	static const uint8_t want_dim[] = {1u, 3u, 5u, 62u, 63u, 7u};
	static const uint8_t want_plain[] = {1u, 6u, 63u, 7u};
	static const uint8_t one[] = {6u};

	check_list(port, sizeof(port), want_dim, sizeof(want_dim));
	check_list(dim, sizeof(dim), want_dim, sizeof(want_dim));
	check_list(plain, sizeof(plain), want_plain, sizeof(want_plain));
	zassert_equal(light_button_next(dim, sizeof(dim), 6u, 6u), 1u, "not in the list");
	zassert_equal(light_button_next(dim, sizeof(dim), 0u, 63u), 63u, "off: the last lit");
	zassert_equal(light_button_next(dim, sizeof(dim), 0u, 4u), 4u);
	zassert_equal(light_button_next(dim, sizeof(dim), 0u, 0u), 1u);
	zassert_equal(light_button_next(one, 1u, 6u, 6u), 6u);
}

ZTEST(light_button, test_last_lit_mode)
{
	struct light_last l;

	light_last_init(&l, 0u);
	zassert_false(light_last_changed(&l));
	light_last_note(&l, 0u, 0u);
	zassert_false(light_last_changed(&l));
	light_last_note(&l, 3u, 1000u);
	light_last_note(&l, 3u, 4000u);
	zassert_false(light_last_due(&l, 5999u));
	zassert_true(light_last_due(&l, 6000u), "5 s from the change, not the last look");
	/* Another mode starts the time again; off or 61 does not. */
	light_last_note(&l, 7u, 6000u);
	light_last_note(&l, 0u, 7000u);
	light_last_note(&l, 61u, 8000u);
	zassert_false(light_last_due(&l, 10999u));
	zassert_true(light_last_due(&l, 11000u));
	zassert_equal(l.mode, 7u);
	light_last_retry(&l, 11000u);
	zassert_false(light_last_due(&l, 15999u));
	zassert_true(light_last_due(&l, 16000u));
	light_last_written(&l, 7u);
	zassert_false(light_last_changed(&l));
	/* Back to the stored mode within the 5 s: nothing to write. */
	light_last_note(&l, 1u, 20000u);
	zassert_true(light_last_changed(&l), "at off it is written at once");
	light_last_note(&l, 7u, 21000u);
	zassert_false(light_last_due(&l, 90000u));
	/* A clock that wraps. */
	light_last_note(&l, 1u, UINT32_MAX - 999u);
	zassert_false(light_last_due(&l, 3999u));
	zassert_true(light_last_due(&l, 4000u));
}

ZTEST(light_button, test_stored_mode_is_checked)
{
	static const uint8_t bad[] = {0u, 61u, 64u, 255u};
	struct light_last l;

	for (size_t i = 0u; i < ARRAY_SIZE(bad); i++) {
		light_last_init(&l, bad[i]);
		zassert_equal(l.mode, 0u, "%u", bad[i]);
		zassert_false(light_last_changed(&l));
	}
	light_last_init(&l, 5u);
	zassert_equal(l.mode, 5u);
	zassert_false(light_last_changed(&l));
}

ZTEST(light_button, test_battery_level)
{
	uint8_t shown = 0u;

	zassert_equal(light_batt_level(4200, 0u), 1u);
	zassert_equal(light_batt_level(3999, 0u), 2u);
	zassert_equal(light_batt_level(3800, 0u), 2u);
	zassert_equal(light_batt_level(3650, 0u), 3u);
	zassert_equal(light_batt_level(3500, 0u), 4u);
	zassert_equal(light_batt_level(3499, 0u), 5u);
	zassert_equal(light_batt_level(-5, 0u), 5u);
	/* Down at the step, up only 50 mV above it. */
	for (int mv = 4200; mv >= 3300; mv--) {
		shown = light_batt_level(mv, shown);
		zassert_equal(shown, light_batt_level(mv, 0u), "%d mV", mv);
	}
	zassert_equal(light_batt_level(3549, 5u), 5u);
	zassert_equal(light_batt_level(3550, 5u), 4u);
	zassert_equal(light_batt_level(4200, 5u), 1u);
	zassert_equal(light_batt_level(3849, 3u), 3u);
	zassert_equal(light_batt_level(3780, 2u), 3u);
}

/* RESETREAS of the nRF52840: OFF (DETECT) is bit 16, VBUS bit 20. */
ZTEST(light_button, test_a_cable_is_no_start)
{
	const uint32_t vbus = BIT(20);
	static const uint32_t others[] = {BIT(0), BIT(1), BIT(2), BIT(3), BIT(16), BIT(18)};

	zassert_true(light_wake_stay_off(vbus, vbus, false));
	zassert_false(light_wake_stay_off(vbus, vbus, true), "pressed at the same moment");
	zassert_false(light_wake_stay_off(0u, vbus, false), "a power-on");
	for (size_t i = 0u; i < ARRAY_SIZE(others); i++) {
		zassert_false(light_wake_stay_off(others[i], vbus, false), "%zu", i);
		zassert_false(light_wake_stay_off(others[i] | vbus, vbus, false), "%zu", i);
	}
	zassert_false(light_wake_stay_off(0u, 0u, false), "a part without the bit");
	zassert_false(light_wake_stay_off(BIT(16), 0u, false));
}

ZTEST(light_button, test_a_press_while_going_off)
{
	pin(false, 100u);
	pin(true, 2100u);
	zassert_equal(holds, 1u);
	/* The hold, however long, its release and a bounce are not a press. */
	wake = false;
	pin(true, 5000u);
	pin(false, 10u);
	pin(true, 10u);
	pin(false, 100u);
	zassert_false(wake);
	/* A quick press is, and so is one that is still down. */
	pin(true, 50u);
	pin(false, 100u);
	zassert_true(wake);
	wake = false;
	pin(false, 1000u);
	zassert_false(wake);
	pin(true, 40u);
	zassert_true(wake);
}

ZTEST_SUITE(light_button, NULL, NULL, before, NULL, NULL);
