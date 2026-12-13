/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/dongle_thread/src/factory_reset_hold.h.
 *
 * Covers: a released pin stops at any elapsed time; the checkpoint chain for
 * the shipping 30 s (3, 10, 20, 30 s), for the range ends 10 s and 60 s, and
 * for a work queue that runs late; the rounded-up countdown; the uptime wrap.
 * Then a model of self_channels.c's wiring (the ISR stamps and reschedules to
 * the first checkpoint, the handler schedules only when nothing is pending)
 * driven by button timelines: a continuous hold resets at exactly the hold, a
 * short hold never does, and press-release-press resets only a full hold
 * after the LAST press, wherever the release falls; and a re-press whose edge
 * the interrupt missed does not inherit the old count when the release
 * spanned a sample.
 */

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/ztest.h>

#include "factory_reset_hold.h"

#define PRESS_MS 30000u
#define NEVER    UINT32_MAX

ZTEST(factory_reset_hold, test_released_always_stops)
{
	static const uint32_t at[] = { 0u, 2999u, 3000u, 29999u, 30000u,
				       UINT32_MAX };

	for (size_t k = 0u; k < ARRAY_SIZE(at); k++) {
		struct factory_reset_hold_step s =
			factory_reset_hold_step(at[k], false, PRESS_MS);

		zassert_equal(s.action, FACTORY_RESET_HOLD_STOP, "at %u", at[k]);
		zassert_false(s.warn);
	}
}

ZTEST(factory_reset_hold, test_fresh_press_waits_silently_for_3_s)
{
	struct factory_reset_hold_step s = factory_reset_hold_step(0u, true, PRESS_MS);

	zassert_equal(s.action, FACTORY_RESET_HOLD_WAIT);
	zassert_false(s.warn, "no countdown before 3 s");
	zassert_equal(s.remaining_s, 30u);
	zassert_equal(s.next_ms, 3000u);

	s = factory_reset_hold_step(2999u, true, PRESS_MS);
	zassert_equal(s.action, FACTORY_RESET_HOLD_WAIT);
	zassert_false(s.warn);
	zassert_equal(s.next_ms, 1u);
}

/* Walk the chain with on-time runs: returns the number of countdown lines
 * and checks each remaining figure against `want` (0-terminated). */
static unsigned int walk(uint32_t press_ms, const uint32_t *want_at,
			 const uint32_t *want_left)
{
	uint32_t t = 0u;
	unsigned int warns = 0u;

	for (;;) {
		struct factory_reset_hold_step s =
			factory_reset_hold_step(t, true, press_ms);

		if (s.action == FACTORY_RESET_HOLD_RESET) {
			zassert_equal(t, press_ms, "reset at %u", t);
			return warns;
		}
		zassert_equal(s.action, FACTORY_RESET_HOLD_WAIT);
		zassert_true(s.next_ms > 0u);
		if (s.warn) {
			zassert_equal(t, want_at[warns], "warn %u at %u", warns, t);
			zassert_equal(s.remaining_s, want_left[warns],
				      "warn %u left %u", warns, s.remaining_s);
			warns++;
		}
		t += s.next_ms;
	}
}

ZTEST(factory_reset_hold, test_chain_30_s)
{
	static const uint32_t at[] = { 3000u, 10000u, 20000u };
	static const uint32_t left[] = { 27u, 20u, 10u };

	zassert_equal(walk(30000u, at, left), 3u);
}

/* The shipped default since 2026-12-12 (Kconfig ANT_DONGLE_FACTORY_RESET_PRESS_MS,
 * apps/dongle_thread/README.md quotes these two lines). */
ZTEST(factory_reset_hold, test_chain_20_s)
{
	static const uint32_t at[] = { 3000u, 10000u };
	static const uint32_t left[] = { 17u, 10u };

	zassert_equal(walk(20000u, at, left), 2u);
}

ZTEST(factory_reset_hold, test_chain_range_ends)
{
	static const uint32_t at10[] = { 3000u };
	static const uint32_t left10[] = { 7u };
	static const uint32_t at60[] = { 3000u, 10000u, 20000u, 30000u, 40000u,
					 50000u };
	static const uint32_t left60[] = { 57u, 50u, 40u, 30u, 20u, 10u };
	/* Not a multiple of 10 s: the last step is capped at the hold. */
	static const uint32_t at15[] = { 3000u, 10000u };
	static const uint32_t left15[] = { 12u, 5u };

	zassert_equal(walk(10000u, at10, left10), 1u);
	zassert_equal(walk(60000u, at60, left60), 6u);
	zassert_equal(walk(15000u, at15, left15), 2u);
}

ZTEST(factory_reset_hold, test_late_runs_round_up_and_catch_up)
{
	struct factory_reset_hold_step s = factory_reset_hold_step(3050u, true, PRESS_MS);

	zassert_equal(s.action, FACTORY_RESET_HOLD_WAIT);
	zassert_true(s.warn);
	zassert_equal(s.remaining_s, 27u, "26.95 s rounds up");
	zassert_equal(s.next_ms, 6950u, "back on the 10 s mark");

	/* A run so late it skipped a mark goes to the next one. */
	s = factory_reset_hold_step(21000u, true, PRESS_MS);
	zassert_equal(s.remaining_s, 9u);
	zassert_equal(s.next_ms, 9000u);

	s = factory_reset_hold_step(29999u, true, PRESS_MS);
	zassert_equal(s.action, FACTORY_RESET_HOLD_WAIT);
	zassert_equal(s.remaining_s, 1u);
	zassert_equal(s.next_ms, 1u);

	s = factory_reset_hold_step(30001u, true, PRESS_MS);
	zassert_equal(s.action, FACTORY_RESET_HOLD_RESET);
}

ZTEST(factory_reset_hold, test_uptime_wrap)
{
	uint32_t edge = 0xFFFFF000u;
	uint32_t now = edge + PRESS_MS; /* wraps past zero */

	zassert_true(now < edge);
	zassert_equal(factory_reset_hold_step(now - edge, true, PRESS_MS).action,
		      FACTORY_RESET_HOLD_RESET);
	zassert_equal(factory_reset_hold_step(now - edge - 1u, true, PRESS_MS).action,
		      FACTORY_RESET_HOLD_WAIT);
}

/*
 * A model of self_channels.c's wiring, at 1 ms resolution. `held(t)` is the
 * pin. A released->held transition is a press edge unless `edge_lost(t)`
 * says the interrupt missed it: the ISR stamps t and reschedules the item to
 * t + 3 s. A due item runs factory_reset_hold_step() on (t - stamp, held(t))
 * and, on WAIT, schedules itself only if nothing is pending (k_work_schedule).
 * Returns the reset time, or NEVER.
 */
typedef bool (*pin_fn)(uint32_t t);

static uint32_t run_model(pin_fn held, pin_fn edge_lost, uint32_t until)
{
	bool pending = false;
	uint32_t due = 0u;
	uint32_t stamp = 0u;
	bool was = false;

	for (uint32_t t = 0u; t <= until; t++) {
		bool now = held(t);

		if (now && !was && (edge_lost == NULL || !edge_lost(t))) {
			stamp = t;
			pending = true;
			due = t + FACTORY_RESET_HOLD_FIRST_MS;
		}
		was = now;

		if (pending && t >= due) {
			struct factory_reset_hold_step s;

			pending = false;
			s = factory_reset_hold_step(t - stamp, now, PRESS_MS);
			if (s.action == FACTORY_RESET_HOLD_RESET) {
				return t;
			}
			if (s.action == FACTORY_RESET_HOLD_WAIT && !pending) {
				pending = true;
				due = t + s.next_ms;
			}
		}
	}
	return NEVER;
}

static uint32_t release_at;
static uint32_t repress_at;

static bool hold_forever(uint32_t t)
{
	ARG_UNUSED(t);
	return true;
}

static bool hold_20_s(uint32_t t)
{
	return t < 20000u;
}

/* Held from 0, released at release_at, pressed again at repress_at. */
static bool press_release_press(uint32_t t)
{
	return t < release_at || t >= repress_at;
}

ZTEST(factory_reset_hold, test_continuous_hold_resets_at_the_hold)
{
	zassert_equal(run_model(hold_forever, NULL, 40000u), PRESS_MS);
}

ZTEST(factory_reset_hold, test_short_hold_never_resets)
{
	zassert_equal(run_model(hold_20_s, NULL, 120000u), NEVER);
}

ZTEST(factory_reset_hold, test_press_release_press_counts_from_the_last_press)
{
	/* Releases on, between and just before checkpoints, gaps from 1 ms. */
	static const uint32_t rel[] = { 2999u, 3000u, 9500u, 10000u, 19999u,
					25000u, 29000u, 29998u, 29999u };
	static const uint32_t gap[] = { 1u, 2u, 500u, 4000u };

	for (size_t i = 0u; i < ARRAY_SIZE(rel); i++) {
		for (size_t j = 0u; j < ARRAY_SIZE(gap); j++) {
			release_at = rel[i];
			repress_at = rel[i] + gap[j];
			zassert_equal(run_model(press_release_press, NULL, 90000u),
				      repress_at + PRESS_MS,
				      "release %u, press again %u", release_at,
				      repress_at);
		}
	}
}

/* The interrupt misses the second press edge. Sampling at every checkpoint
 * is what still keeps it from resetting at the first press's 30 s. */
static bool lose_repress_edge(uint32_t t)
{
	return t == repress_at;
}

ZTEST(factory_reset_hold, test_lost_edge_cannot_inherit_an_old_count)
{
	/* The release covers a checkpoint (20 s), so the chain stops there;
	 * with the edge lost nothing restarts it until the next press. */
	release_at = 15000u;
	repress_at = 25000u;
	zassert_equal(run_model(press_release_press, lose_repress_edge, 90000u),
		      NEVER);
}

ZTEST_SUITE(factory_reset_hold, NULL, NULL, NULL, NULL, NULL);
