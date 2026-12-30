/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/bike_light/src/light_slot.h.
 *
 * Covers: the gap between two grids is 0 to half a period, symmetric, and
 * blind to whole periods and to clock wrap; no move without two fresh
 * stamps, a move inside the guard and none at it; the reopen offset lands
 * the first 0x23 frame on the light's own place, a period or more
 * from now, and with no fresh shared frame it opens at once; the offset in
 * 1/32768 s; from every starting phase, eight secondaries end clear of both of
 * the main's slots after at most one move, and those that move together land
 * apart; and grids drifting 40 ppm apart for two hours, checked once
 * a second, never come closer than either guard less one second's drift.
 */

#include <zephyr/ztest.h>

#include <radiant/radiant_light_master.h>

#include "light_slot.h"

#define P     LIGHT_CLOCK_PERIOD_US
#define GUARD LIGHT_SLOT_GUARD_US
#define MAIN_GUARD LIGHT_SLOT_MAIN_GUARD_US
#define MAIN_OFF 2000u /* how far a main's 0x23 may be from half a period */
#define N_SEC RADIANT_LIGHT_MAX_SECONDARIES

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
	zassert_false(light_slot_crossing(now, sh + 2u * P + P / 4u, sh), "a quarter");
	/* Across the wrap. */
	zassert_true(light_slot_crossing(40u, 20u, 0xFFFFFFF0u));
}

/* A light on its main's own 0x23, half a period from the shared slot. */
ZTEST(light_slot, test_crossing_the_mains_own_slot)
{
	const uint32_t now = 40u * P;
	const uint32_t sh = now - 3u * P;
	const uint32_t half = sh + 2u * P + P / 2u;

	zassert_true(light_slot_crossing(now, half, sh), "on it");
	zassert_true(light_slot_crossing(now, half + MAIN_GUARD - 1u, sh), "inside, ahead");
	zassert_true(light_slot_crossing(now, half - MAIN_GUARD + 1u, sh), "inside, behind");
	zassert_false(light_slot_crossing(now, half + MAIN_GUARD, sh), "at the guard");
	zassert_false(light_slot_crossing(now, half - MAIN_GUARD, sh), "at the guard, behind");
}

static void check_reopen(uint32_t now, uint32_t sh, uint8_t index)
{
	uint32_t off = light_slot_reopen_us(now, sh, index);
	uint32_t first = now + P + off;

	zassert_true(off >= LIGHT_SLOT_SLACK_US, "now %u sh %u off %u", now, sh, off);
	zassert_true(off < P + LIGHT_SLOT_SLACK_US, "now %u sh %u off %u", now, sh, off);
	zassert_equal(light_slot_gap_us(first, sh + light_slot_place_us(index)), 0u,
		      "now %u sh %u light %u", now, sh, index);
}

ZTEST(light_slot, test_reopen_lands_on_the_lights_place)
{
	static const uint32_t ages[] = {0u, 1u, 2000u, P / 2u - 2001u, P / 2u - 1999u, P / 2u,
					P - 1u, P, 3u * P + 17u, LIGHT_SLOT_FRESH_US};

	for (uint8_t index = 2u; index < 2u + N_SEC; index++) {
		for (unsigned int i = 0u; i < ARRAY_SIZE(ages); i++) {
			check_reopen(50000000u, 50000000u - ages[i], index);
			/* Across the wrap (0 is "no frame": never the stamp). */
			check_reopen(0xFFFFFFF0u + ages[i], 0xFFFFFFF0u, index);
		}
	}
	/* Another maker's main may have more, up to index 63; and 0 is a light
	 * that left its network while the channel closed. */
	for (uint8_t index = 0u; index < 64u; index++) {
		check_reopen(50000000u, 49000000u, index);
	}
}

ZTEST(light_slot, test_reopen_without_a_fresh_main)
{
	zassert_equal(light_slot_reopen_us(50000000u, 0u, 2u), LIGHT_SLOT_SLACK_US);
	zassert_equal(light_slot_reopen_us(50000000u, 50000000u - LIGHT_SLOT_FRESH_US - 1u, 2u),
		      LIGHT_SLOT_SLACK_US);
}

/* The main's 0x23, its shared slot and all eight secondaries, each from every
 * phase it can join in, to the microsecond: at most one move, after which it
 * is clear of both the main's slots and does not move again. The main's own slot
 * is up to 2 ms off half a period (radiant_channel.c's place_master()). */
ZTEST(light_slot, test_every_phase_ends_clear_of_the_main)
{
	const uint32_t sh = 50000000u;
	const uint32_t now = sh + 2u * P;
	uint32_t moved = 0u, bad = 0u, bad_phase = 0u;

	for (uint8_t index = 2u; index < 2u + N_SEC; index++) {
		for (uint32_t phase = 0u; phase < P; phase++) {
			uint32_t at = sh + phase;

			if (light_slot_crossing(now, at, sh)) {
				at = now + P + light_slot_reopen_us(now, sh, index);
				moved++;
			}
			if (light_slot_crossing(at, at, sh) ||
			    light_slot_gap_us(at, sh) < GUARD ||
			    light_slot_gap_us(at, sh + P / 2u - MAIN_OFF) < MAIN_GUARD - MAIN_OFF ||
			    light_slot_gap_us(at, sh + P / 2u + MAIN_OFF) < MAIN_GUARD - MAIN_OFF) {
				bad++;
				bad_phase = phase;
			}
		}
	}
	zassert_equal(bad, 0u, "%u starts end on the main, the last at %u us", bad, bad_phase);
	/* Two guards of a sixth and two of a twelfth: half of all phases. */
	zassert_within(moved, N_SEC * P / 2u, 100u, "%u moves", moved);
}

/* Secondaries that move at one moment land about 5 ms apart: a searching
 * controller is disturbed within about 3 ms (light_slot.h). */
ZTEST(light_slot, test_secondaries_that_move_together_land_apart)
{
	const uint32_t sh = 50000000u;
	const uint32_t now = sh + 777u;

	for (uint8_t a = 2u; a < 2u + N_SEC; a++) {
		for (uint8_t b = 2u; b < a; b++) {
			uint32_t gap = light_slot_gap_us(light_slot_reopen_us(now, sh, a),
							 light_slot_reopen_us(now, sh, b));

			zassert_true(gap >= 5000u, "lights %u and %u: %u us", a, b, gap);
		}
	}
}

/* Nothing heard since the shared channel opened: the light is taken to be on the
 * shared slot, and one move puts it clear of a main that is up to 4 ms from there. */
ZTEST(light_slot, test_deaf_light_moves_clear)
{
	const uint32_t now = 50000000u;
	const uint32_t lt = now - 100u;

	zassert_equal(light_slot_shared_at(lt, 0u), lt);
	zassert_equal(light_slot_shared_at(lt, 7u), 7u, "a frame heard is the better guide");
	zassert_true(light_slot_must_move(now, lt, 0u));
	zassert_true(light_slot_must_move(now, lt, lt), "on it");
	zassert_false(light_slot_must_move(now, lt, lt - P / 4u), "heard, and clear");
	zassert_equal(light_slot_check_us(0u), LIGHT_SLOT_DEAF_AGAIN_US);
	zassert_equal(light_slot_check_us(1u), LIGHT_SLOT_CHECK_US);
	for (uint8_t index = 2u; index <= 9u; index++) {
		uint32_t to = now + P + light_slot_reopen_us(now, light_slot_shared_at(lt, 0u),
							     index);

		for (int32_t off = -4000; off <= 4000; off += 500) {
			zassert_false(light_slot_crossing(to, to, lt + (uint32_t)off),
				      "index %u, main %d us off", index, off);
		}
	}
}

ZTEST(light_slot, test_offset_counts)
{
	zassert_equal(light_slot_offset_counts(0u), 0u);
	zassert_equal(light_slot_offset_counts(2000u), 65u);
	zassert_equal(light_slot_offset_counts(P), 4084u, "a period is 4084 counts");
	zassert_equal(light_slot_offset_counts(P + LIGHT_SLOT_SLACK_US), 4149u);
}

/* The light's own grid against its main's at 40 ppm: 5 us a period, 40 us a
 * second, for two hours, each light and both directions. It starts just outside
 * the shared slot's guard. The requirement is that it never comes inside either
 * guard, and how seldom it moves; the count only shows it kept moving.
 * The clock wraps at about 4295 s, inside the run. */
static void drift(uint8_t index, int32_t per_period)
{
	/* light_slot.h: 6, 4 and 2 minutes. */
	const unsigned int apart = index < 4u ? 380u : index < 8u ? 250u : 125u;
	const uint32_t p_light = P + (uint32_t)per_period;
	uint32_t sh_next = 1000u;               /* next shared frame */
	uint32_t lt_next = 1000u + (per_period > 0 ? P - GUARD - 500u : GUARD + 500u);
	uint32_t sh_last = 0u, lt_last = 0u;
	uint32_t min_gap = P, min_main = P;
	unsigned int moves = 0u;
	unsigned int last_move_s = 0u;
	unsigned int min_apart_s = UINT32_MAX;

	for (unsigned int s = 1u; s <= 7200u; s++) {
		uint32_t now = s * LIGHT_SLOT_CHECK_US; /* wraps */

		while ((int32_t)(sh_next - now) <= 0) {
			sh_last = sh_next;
			sh_next += P;
		}
		while ((int32_t)(lt_next - now) <= 0) {
			lt_last = lt_next;
			lt_next += p_light;
		}
		min_gap = MIN(min_gap, light_slot_gap_us(lt_last, sh_last));
		min_main = MIN(min_main, light_slot_gap_us(lt_last, sh_last + P / 2u));
		if (light_slot_crossing(now, lt_last, sh_last)) {
			/* Close, EVENT_CHANNEL_CLOSED, reopen: the light's
			 * next frame is a period and the offset away. */
			lt_next = now + P + light_slot_reopen_us(now, sh_last, index);
			lt_last = 0u;
			if (moves > 0u) {
				min_apart_s = MIN(min_apart_s, s - last_move_s);
			}
			last_move_s = s;
			moves++;
		}
	}
	zassert_true(moves >= 2u, "light %u: %u moves", index, moves);
	zassert_true(min_apart_s >= apart, "light %u: moves %u s apart", index, min_apart_s);
	/* One second's drift: 8 or 9 periods of 5 us. */
	zassert_true(min_gap + 9u * 5u >= GUARD, "light %u: gap %u", index, min_gap);
	zassert_true(min_main + 9u * 5u >= MAIN_GUARD, "light %u: %u from the main's 0x23",
		     index, min_main);
}

ZTEST(light_slot, test_drifting_grids_never_meet)
{
	for (uint8_t index = 2u; index < 2u + N_SEC; index++) {
		drift(index, 5);
		drift(index, -5);
	}
}

ZTEST_SUITE(light_slot, NULL, NULL, NULL, NULL, NULL);
