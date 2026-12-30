/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/bike_light/src/light_clock.h,
 * light_glue.h and radiant_light_master.
 *
 * Covers: the pattern does not step when the clock's reference changes. A light
 * goes at random between its own 0x23 frames, a main's 0x24 frames and those a
 * secondary receives (from a main that sends no marker, so nothing sets the
 * phase), each on a grid of its own, at any place. Events are up to 5 ms late, one in
 * ten over 0.4 ms, and some are lost. Checked at every event: the place in the
 * cycle just before and just after. And after each change, once it has settled:
 * the place against the free-running clock.
 */

#include <zephyr/ztest.h>

#include <string.h>

#include "light_glue.h"

#define PNUM 4084000000ull /* a period in us, times 32768 */
/* At one event, in 1/32768 s: 0.5 ms. It is what two crystals may drift while a
 * secondary hears nothing for 2 s; a late frame can use it up. */
#define STEP_MAX 17
/* And where a hold starts: it counts from the message, so an event handled 5 ms late
 * takes the pattern back by up to that. */
#define STEP_HOLD_MAX 164
/* What a change may leave for good: 1 ms. */
#define LEFT_MAX 33

enum ref { R_LIGHT, R_MAIN, R_RX, R_N };

static struct radiant_light_master lm;
static struct light_clock clk;
static uint64_t t_us; /* the light's clock, from 0; the light sees t0 + t_us */
static uint32_t t0;
static uint32_t seed;

static uint32_t rnd(uint32_t n)
{
	seed = seed * 1664525u + 1013904223u;
	return (uint32_t)(((uint64_t)seed * n) >> 32);
}

static uint32_t late_us(void)
{
	return rnd(10u) != 0u ? 150u + rnd(250u) : 150u + rnd(4850u);
}

/* Where the light is less where the free-running clock is. */
static int32_t off_line(void)
{
	uint16_t line = (uint16_t)((t_us % 2000000u) * 512u / 15625u);
	uint16_t pos = radiant_light_master_cycle_pos(
		&lm, light_clock_since(&clk, t0 + (uint32_t)t_us));

	return (int16_t)(uint16_t)(pos - line);
}

static void init(uint32_t s)
{
	struct radiant_light_master_cfg c;

	memset(&c, 0, sizeof(c));
	c.light_type = RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT;
	c.std_modes = BIKE_LIGHT_STD_MODES;
	c.beacon_modes = true;
	c.battery = RADIANT_PROFILE_LIGHT_BATTERY_GOOD;
	c.initial_mode = RADIANT_LIGHT_MODE_BEACON;
	c.device_number = 4242u;
	c.trans_type = 0x75u;
	c.group_sync = true;
	zassert_ok(radiant_light_master_init(&lm, &c));
	memset(&clk, 0, sizeof(clk));
	seed = s * 2654435761u + 1u;
	t_us = 0u;
	t0 = s % 2u != 0u ? 0u - rnd(100000000u) : rnd(0xFFFFFFFFu); /* half wrap on the way */
}

struct result {
	int32_t step;           /* the worst at one event */
	int32_t left[R_N][R_N]; /* the worst a change left */
	uint32_t changes, holds;
};

static void note(int32_t *worst, int32_t d)
{
	d = (int16_t)(uint16_t)d;
	*worst = MAX(*worst, d < 0 ? -d : d);
}

/* One light, `n` changes. `loss`: one event in 16 has no report. `holds`: group
 * corrections of up to 0.24 s back, in progress over some of the changes. (One that
 * needs a second flash can step by 0.25 s when no message is counted for 2 s, as
 * in a search: the budget for that flash comes with a tick.) */
static void one(uint32_t s, uint32_t n, bool loss, bool holds, struct result *r)
{
	uint64_t grid[R_N];
	enum ref ref = R_LIGHT;
	enum ref was = R_LIGHT;
	int32_t before = 0;
	uint8_t body[8] = {0u, RADIANT_PROFILE_LIGHT_PAGE_REQUEST, 0xFFu, 0xFFu, 0xFFu, 1u, 1u, 1u};

	init(s);
	grid[R_LIGHT] = rnd(125000u);
	for (uint32_t k = 0u; k <= n; k++) {
		uint32_t msgs = 12u + rnd(60u);
		uint64_t timer = 0u;

		if (k > 0u) {
			before = off_line();
			was = ref;
			ref = (enum ref)((ref + 1u + rnd(R_N - 1u)) % R_N);
			light_clock_new_grid(&clk);
			r->changes++;
			if (ref != R_LIGHT || rnd(4u) == 0u) {
				/* A new grid; the 0x23 one mostly stays (light_slot.h). */
				grid[ref] = t_us + rnd(125000u);
			}
			if (ref == R_RX) {
				/* Its search: up to 30 s without a frame. */
				grid[ref] += rnd(2u) != 0u ? rnd(30000000u) : 0u;
			}
		}
		/* The next message of that grid. */
		for (uint32_t m = 0u, i = (uint32_t)(t_us > grid[ref] ? (t_us - grid[ref]) * 32768u /
								     PNUM + 1u : 0u);
		     m < msgs; i++, m++) {
			uint64_t at = grid[ref] + (uint64_t)i * PNUM / 32768u + late_us();
			bool gone = loss && m != 0u && rnd(ref == R_RX ? 2u : 16u) == 0u;
			int32_t p;

			while (timer != 0u && timer <= at) {
				uint32_t lag = late_us();

				t_us = MAX(t_us, MIN(timer + lag, at));
				p = off_line();
				if (light_clock_timer(&clk, t0 + (uint32_t)t_us)) {
					radiant_light_master_tick(&lm);
				}
				note(&r->step, off_line() - p);
				timer += LIGHT_CLOCK_PERIOD_US;
			}
			t_us = MAX(t_us, at);
			if (gone) {
				continue;
			}
			p = off_line();
			if (ref == R_RX) {
				(void)light_secondary_rx(&lm, &clk, t0 + (uint32_t)t_us, body);
				timer = t_us + LIGHT_CLOCK_PERIOD_US;
			} else {
				light_event_ticks(&lm, &clk, t0 + (uint32_t)t_us);
			}
			note(&r->step, off_line() - p);
			if (holds && rnd(8u) == 0u && lm.hold_left == 0u &&
			    lm.hold_budget == RADIANT_LIGHT_HOLD_BUDGET) {
				radiant_light_master_group_correct(&lm, -(int32_t)rnd(8000u));
				r->holds++;
			}
		}
		if (k > 0u && !holds) {
			note(&r->left[was][ref], off_line() - before);
		}
	}
}

ZTEST(light_step, test_no_step_on_any_change)
{
	static const char *const name[R_N] = {"0x23", "main", "secondary"};
	struct result r = {0};

	for (uint32_t s = 0u; s < 400u; s++) {
		one(s, 12u, (s & 2u) != 0u, false, &r);
	}
	TC_PRINT("%u changes: worst step at an event %d us\n", r.changes, r.step * 15625 / 512);
	for (uint8_t a = 0u; a < R_N; a++) {
		for (uint8_t b = 0u; b < R_N; b++) {
			if (a != b) {
				TC_PRINT("%s to %s: at most %d us left\n", name[a], name[b],
					 r.left[a][b] * 15625 / 512);
			}
		}
	}
	zassert_true(r.step <= STEP_MAX, "%d counts", r.step);
	for (uint8_t a = 0u; a < R_N; a++) {
		for (uint8_t b = 0u; b < R_N; b++) {
			zassert_true(r.left[a][b] <= LEFT_MAX, "%s to %s: %d counts", name[a],
				     name[b], r.left[a][b]);
		}
	}
}

/* The same with holds in progress: the place stands still in a flash meanwhile,
 * and no change of the grid makes it jump. */
ZTEST(light_step, test_no_step_in_a_hold)
{
	struct result r = {0};

	for (uint32_t s = 0u; s < 400u; s++) {
		one(s, 12u, false, true, &r);
	}
	TC_PRINT("%u changes, %u holds: worst step at an event %d us\n", r.changes, r.holds,
		 r.step * 15625 / 512);
	zassert_true(r.step <= STEP_HOLD_MAX, "%d counts", r.step);
}

ZTEST_SUITE(light_step, NULL, NULL, NULL, NULL, NULL);
