/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/bike_light/src/light_slot.h.
 *
 * Covers: the gap between two grids is 0 to half a period, symmetric, and
 * blind to whole periods and to clock wrap; no move without two fresh
 * stamps, a move inside the guard and none at it; the reopen offset lands
 * the first 0x23 frame half a period from the shared grid, a period or more
 * from now, and with no fresh shared frame it opens at once; the offset in
 * 1/32768 s; and two grids drifting 40 ppm apart for two hours, checked once
 * a second, never come closer than the guard less one second's drift.
 */

#include <zephyr/ztest.h>

#include "light_slot.h"

#define P     LIGHT_CLOCK_PERIOD_US
#define GUARD LIGHT_SLOT_GUARD_US

ZTEST(light_slot, test_gap)
{
	zassert_equal(light_slot_gap_us(1000u, 1000u), 0u);
	zassert_equal(light_slot_gap_us(1000u + 5u * P, 1000u), 0u, "whole periods");
	zassert_equal(light_slot_gap_us(1300u, 1000u), 300u);
	zassert_equal(light_slot_gap_us(1000u, 1300u), 300u, "symmetric");
	zassert_equal(light_slot_gap_us(1000u + 3u * P - 300u, 1000u), 300u, "just behind");
	zassert_equal(light_slot_gap_us(1000u + P / 2u, 1000u), P / 2u, "the farthest");
	zassert_equal(light_slot_gap_us(1000u + P / 2u + 1u, 1000u), P / 2u - 1u, "P is even");
	/* Across the wrap: b just below 2^32, a just past it. */
	zassert_equal(light_slot_gap_us(200u + P, 0xFFFFFF00u), 456u);
}

ZTEST(light_slot, test_crossing_needs_two_fresh_stamps)
{
	uint32_t now = 50000000u;

	zassert_false(light_slot_crossing(now, 0u, now - 100u), "no 0x23 frame yet");
	zassert_false(light_slot_crossing(now, now - 100u, 0u), "no shared frame yet");
	zassert_false(light_slot_crossing(now, now - 100u, now - LIGHT_SLOT_FRESH_US - 1u),
		      "a stale shared frame");
	zassert_false(light_slot_crossing(now, now - LIGHT_SLOT_FRESH_US - 1u, now - 100u),
		      "a stale 0x23 frame");
	zassert_true(light_slot_crossing(now, now - 100u, now - 200u));
}

ZTEST(light_slot, test_crossing_guard)
{
	uint32_t now = 50000000u;
	uint32_t sh = now - 3u * P - 1000u;

	zassert_true(light_slot_crossing(now, sh + 2u * P + GUARD - 1u, sh), "inside, ahead");
	zassert_true(light_slot_crossing(now, sh + 2u * P - GUARD + 1u, sh), "inside, behind");
	zassert_false(light_slot_crossing(now, sh + 2u * P + GUARD, sh), "at the guard");
	zassert_false(light_slot_crossing(now, sh + 2u * P - GUARD, sh), "at the guard, behind");
	zassert_false(light_slot_crossing(now, sh + 2u * P + P / 2u, sh), "half a period");
	/* Across the wrap. */
	zassert_true(light_slot_crossing(40u, 20u, 0xFFFFFFF0u));
}

static void check_reopen(uint32_t now, uint32_t sh)
{
	uint32_t off = light_slot_reopen_us(now, sh);
	uint32_t first = now + P + off;

	zassert_true(off >= LIGHT_SLOT_SLACK_US, "now %u sh %u off %u", now, sh, off);
	zassert_true(off < P + LIGHT_SLOT_SLACK_US, "now %u sh %u off %u", now, sh, off);
	zassert_equal(light_slot_gap_us(first, sh), P / 2u, "now %u sh %u", now, sh);
}

ZTEST(light_slot, test_reopen_lands_half_a_period_away)
{
	static const uint32_t ages[] = {0u, 1u, 2000u, P / 2u - 2001u, P / 2u - 1999u, P / 2u,
					P - 1u, P, 3u * P + 17u, LIGHT_SLOT_FRESH_US};

	for (unsigned int i = 0u; i < ARRAY_SIZE(ages); i++) {
		check_reopen(50000000u, 50000000u - ages[i]);
		/* Across the wrap (0 is "no frame": never the stamp). */
		check_reopen(0xFFFFFFF0u + ages[i], 0xFFFFFFF0u);
	}
}

ZTEST(light_slot, test_reopen_without_a_fresh_main)
{
	zassert_equal(light_slot_reopen_us(50000000u, 0u), LIGHT_SLOT_SLACK_US);
	zassert_equal(light_slot_reopen_us(50000000u, 50000000u - LIGHT_SLOT_FRESH_US - 1u),
		      LIGHT_SLOT_SLACK_US);
}

ZTEST(light_slot, test_offset_counts)
{
	zassert_equal(light_slot_offset_counts(0u), 0u);
	zassert_equal(light_slot_offset_counts(2000u), 65u);
	zassert_equal(light_slot_offset_counts(P), 4084u, "a period is 4084 counts");
	zassert_equal(light_slot_offset_counts(P + LIGHT_SLOT_SLACK_US), 4149u);
}

/* The light's own grid runs 40 ppm slow against its main's: 5 us a period,
 * 40 us a second, so its frames fall later against the shared grid. It
 * starts just outside the guard on the side it drifts toward (first move
 * at about 13 s); from half a period away it reaches the guard again in
 * about 1038 s, so two hours hold about seven moves, never two close together.
 * The requirement is the gap (never inside the guard) and the spacing; the
 * count only shows the light kept moving.
 * The clock wraps at about 4295 s, inside the run. */
ZTEST(light_slot, test_drifting_grids_never_meet)
{
	const uint32_t p_light = P + 5u;
	uint32_t sh_next = 1000u;               /* next shared frame */
	uint32_t lt_next = 1000u + P - GUARD - 500u; /* next 0x23 frame */
	uint32_t sh_last = 0u, lt_last = 0u;
	uint32_t min_gap = P;
	unsigned int moves = 0u;
	unsigned int last_move_s = 0u;
	unsigned int min_apart_s = UINT32_MAX;

	for (unsigned int s = 1u; s <= 7200u; s++) {
		uint32_t now = s * LIGHT_SLOT_CHECK_US; /* wraps */
		uint32_t gap;

		while ((int32_t)(sh_next - now) <= 0) {
			sh_last = sh_next;
			sh_next += P;
		}
		while ((int32_t)(lt_next - now) <= 0) {
			lt_last = lt_next;
			lt_next += p_light;
		}
		gap = light_slot_gap_us(lt_last, sh_last);
		min_gap = MIN(min_gap, gap);
		if (light_slot_crossing(now, lt_last, sh_last)) {
			/* Close, EVENT_CHANNEL_CLOSED, reopen: the light's
			 * next frame is a period and the offset away. */
			lt_next = now + P + light_slot_reopen_us(now, sh_last);
			lt_last = 0u;
			if (moves > 0u) {
				min_apart_s = MIN(min_apart_s, s - last_move_s);
			}
			last_move_s = s;
			moves++;
		}
	}
	zassert_true(moves >= 2u, "moves %u", moves);
	zassert_true(min_apart_s >= 1000u, "moves %u s apart", min_apart_s);
	/* One second's drift: 8 periods of 5 us. */
	zassert_true(min_gap + 8u * 5u >= GUARD, "min gap %u", min_gap);
}

ZTEST_SUITE(light_slot, NULL, NULL, NULL, NULL, NULL);
