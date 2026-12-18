/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The fast-beacon timing offset (CONFIG_RADIANT_FAST_SLOT_OFFSET,
 * radiant_fast_offset.h), scenario radiant.api.fast_offset.
 *
 * The published vectors come from tools/gen_fast_offset_vectors.py, a second
 * implementation of the function. The channel cases drive radiant_channel.c
 * directly on a spare channel with the scheduler locked, so the api event
 * thread never sees that channel; test_api.c checks the same thing end to end
 * through the scheduler for one master.
 */
#include <zephyr/ztest.h>
#include <zephyr/kernel.h>
#include <string.h>

#include <radiant/radiant_channel.h>

#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
#include <radiant/radiant_fast_offset.h>
#include "fast_offset_vectors.h"

#define FCH    (RADIANT_CHANNEL_COUNT - 1u)
#define FPER   273u                      /* 120 Hz: a gear changer's beacon */
#define FDEV   30001u                    /* the act_latency spike's component */
#define FTYPE  0x74u
#define FTT    5u
#define CYCLE  RADIANT_FAST_OFFSET_SLOTS
#define T0     ((radiant_time_t)5000000000ull)

static radiant_time_t fper_us(void)
{
	return radiant_channel_counts_to_us(FPER);
}

static radiant_time_t off(uint32_t idx)
{
	return radiant_fast_offset_us(FDEV, FTT, (uint8_t)(idx % CYCLE));
}

static void fch_master_open(void)
{
	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(FCH, RADIANT_CH_TYPE_MASTER_BIT, 0u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_id_set(FCH, FDEV, FTYPE, FTT));
	zassert_equal(RADIANT_CH_OK, radiant_channel_period_set(FCH, FPER));
	zassert_equal(RADIANT_CH_OK, radiant_channel_fast_offset_set(FCH, true));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(FCH, 0u, T0));
}

static void fch_done(void)
{
	(void)radiant_channel_close(FCH, T0);
	(void)radiant_channel_unassign(FCH);
	k_sched_unlock();
}

/* Send the slot that is due, `late` us after the instant it was handed out
 * (a backend's own error on the achieved t_sync). Returns that instant. */
static radiant_time_t send_due(int late)
{
	radiant_time_t t = radiant_channel_next_slot(FCH);

	radiant_channel_on_slot(FCH, (radiant_time_t)((int64_t)t + late));
	return t;
}

ZTEST(api, test_fast_offset_matches_the_published_vectors)
{
	size_t i;

	for (i = 0u; i < ARRAY_SIZE(fast_offset_vectors); i++) {
		const struct fast_offset_vector *v = &fast_offset_vectors[i];

		for (uint8_t s = 0u; s < CYCLE; s++) {
			zassert_equal(v->us[s], radiant_fast_offset_us(v->devnum, v->tt, s),
				      "#%u tt 0x%02x slot %u", v->devnum, v->tt, s);
		}
	}
}

ZTEST(api, test_fast_offset_range_slot_zero_and_neighbours)
{
	uint32_t differ = 0u;

	for (uint32_t dev = 0u; dev < 65536u; dev += 251u) {
		zassert_equal(0u, radiant_fast_offset_us((uint16_t)dev, FTT, 0u), "slot 0 moved");
		zassert_equal(0u, radiant_fast_offset_us((uint16_t)dev, FTT, CYCLE), "outside the cycle");
		zassert_equal(0u, radiant_fast_offset_us((uint16_t)dev, FTT, 255u), "outside the cycle");
		for (uint8_t s = 1u; s < CYCLE; s++) {
			zassert_true(radiant_fast_offset_us((uint16_t)dev, FTT, s) <=
					     RADIANT_FAST_OFFSET_MAX_US);
		}
	}
	/* Adjacent numbers (two parts from one batch) get unrelated patterns. */
	for (uint8_t s = 1u; s < CYCLE; s++) {
		differ += radiant_fast_offset_us(23001u, FTT, s) !=
			  radiant_fast_offset_us(23002u, FTT, s);
	}
	zassert_true(differ >= 27u, "23001 and 23002 share %u of 29 slots", 29u - differ);
	/* The extended number counts; the low nibble of the type does not. */
	zassert_not_equal(radiant_fast_offset_us(1u, 0x05u, 1u), radiant_fast_offset_us(1u, 0x15u, 1u));
	zassert_equal(radiant_fast_offset_us(1u, 0x05u, 1u), radiant_fast_offset_us(1u, 0x01u, 1u));
}

/* Every slot goes out at grid + offset, and after 10,000 of them the grid is
 * exactly where 10,000 periods put it: nothing accumulates, even when the
 * backend reports each transmit a few microseconds off. */
ZTEST(api, test_fast_offset_master_grid_does_not_drift_over_10000_slots)
{
	radiant_time_t g0;

	k_sched_lock();
	fch_master_open();
	g0 = radiant_channel_next_slot(FCH);
	zassert_not_equal(RADIANT_TIME_NEVER, g0);
	for (uint32_t k = 0u; k < 10000u; k++) {
		radiant_time_t t = send_due((int)(k % 7u) - 3);

		zassert_equal(g0 + k * fper_us() + off(k), t,
			      "slot %u at %lld us from its place", k,
			      (long long)((int64_t)t - (int64_t)(g0 + k * fper_us() + off(k))));
	}
	zassert_equal(g0 + 10000u * fper_us() + off(10000u), radiant_channel_next_slot(FCH));
	fch_done();
}

/* A missed slot moves the index with the grid, and the slot after it is still
 * the right one of the pattern. */
ZTEST(api, test_fast_offset_master_missed_slots_keep_the_pattern)
{
	radiant_time_t g0;

	k_sched_lock();
	fch_master_open();
	g0 = radiant_channel_next_slot(FCH);
	(void)send_due(0);
	(void)radiant_channel_on_slot_missed(FCH, T0);
	(void)radiant_channel_on_slot_missed(FCH, T0);
	zassert_equal(g0 + 3u * fper_us() + off(3u), send_due(0));
	zassert_equal(g0 + 7u * fper_us() + off(7u), radiant_channel_slot_after(FCH, 3u));
	fch_done();
}

/* The grid instant (what a handoff publishes as the phase) carries no offset. */
ZTEST(api, test_fast_offset_grid_slot_is_the_grid)
{
	radiant_time_t g0;

	k_sched_lock();
	fch_master_open();
	g0 = radiant_channel_grid_slot(FCH);
	for (uint32_t k = 0u; k < CYCLE; k++) {
		zassert_equal(g0 + k * fper_us(), radiant_channel_grid_slot(FCH));
		zassert_equal(g0 + k * fper_us() + off(k), send_due(0));
	}
	fch_done();
}

/* Into standby on slot 7, whose transmit was already staged at its offset: it
 * goes out there, and every kept slot after it is exact, on the grid, 30 apart. */
ZTEST(api, test_fast_offset_standby_slots_are_exact)
{
	radiant_time_t g0;
	radiant_time_t staged;
	bool moved;

	k_sched_lock();
	fch_master_open();
	g0 = radiant_channel_next_slot(FCH);
	for (uint32_t k = 0u; k < 7u; k++) {
		(void)send_due(0);
	}
	staged = radiant_channel_next_slot(FCH);
	zassert_equal(g0 + 7u * fper_us() + off(7u), staged);
	zassert_equal(RADIANT_CH_OK, radiant_channel_slot_every_set(FCH, CYCLE, T0, &moved));
	zassert_false(moved);
	radiant_channel_on_slot(FCH, staged);
	for (uint32_t k = 1u; k <= 100u; k++) {
		zassert_equal(g0 + (7u + k * CYCLE) * fper_us(), send_due(0),
			      "standby beacon %u is not exact", k);
	}
	fch_done();
}

/* Out of standby between two kept slots: the slot pulled back is the right one
 * of the pattern, and the kept slot, reached again, is index 0 (no offset). */
ZTEST(api, test_fast_offset_slow_to_fast_keeps_the_index)
{
	radiant_time_t kept;
	bool moved;

	k_sched_lock();
	fch_master_open();
	zassert_equal(RADIANT_CH_OK, radiant_channel_slot_every_set(FCH, CYCLE, T0, &moved));
	(void)send_due(0);
	kept = send_due(0);               /* a kept slot: index 0 */
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_slot_every_set(FCH, 1u, kept + 5u * fper_us() + fper_us() / 2u,
						     &moved));
	zassert_true(moved);
	zassert_equal(kept + 6u * fper_us() + off(6u), radiant_channel_next_slot(FCH),
		      "woke on the wrong slot of the pattern");
	for (uint32_t k = 6u; k < CYCLE; k++) {
		zassert_equal(kept + k * fper_us() + off(k), send_due(0));
	}
	zassert_equal(kept + CYCLE * fper_us(), radiant_channel_next_slot(FCH),
		      "the kept slot came back with an offset");
	fch_done();
}

/* A slave of an offset master. Frames at grid + offset + a little receive
 * jitter, the slave's window at next_slot +/- guard. Returns the guard at the
 * end and counts frames that fell outside the window. */
static uint32_t slave_run(bool option, bool master_offsets, uint32_t start_idx, uint32_t slots,
			  uint32_t *outside, uint32_t *locked_after)
{
	struct radiant_channel_id id = {FDEV, FTYPE, FTT};
	radiant_time_t g0 = T0 + 100000u;
	uint32_t guard = 0u;

	*outside = 0u;
	*locked_after = UINT32_MAX;
	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(FCH, 0u, 0u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_id_set(FCH, FDEV, FTYPE, FTT));
	zassert_equal(RADIANT_CH_OK, radiant_channel_period_set(FCH, FPER));
	if (option) {
		zassert_equal(RADIANT_CH_OK, radiant_channel_fast_offset_set(FCH, true));
	}
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(FCH, 0u, T0));
	radiant_channel_on_acquired(FCH, &id,
				    g0 + start_idx * fper_us() +
					    (master_offsets ? off(start_idx) : 0u));
	for (uint32_t k = 1u; k <= slots; k++) {
		uint32_t i = start_idx + k;
		radiant_time_t t = g0 + i * fper_us() + (master_offsets ? off(i) : 0u) +
				   (radiant_time_t)((k * 7u) % 5u) - 2u;
		radiant_time_t w = radiant_channel_next_slot(FCH);

		guard = radiant_channel_guard_us(FCH);
		if (t + guard >= w && t <= w + guard) {
			radiant_channel_on_slot(FCH, t);
		} else {
			(*outside)++;
			(void)radiant_channel_on_slot_missed(FCH, w + guard);
		}
		if (*locked_after == UINT32_MAX && guard <= RADIANT_CHANNEL_GUARD_MAX_US &&
		    k > 1u) {
			*locked_after = k;
		}
	}
	guard = radiant_channel_guard_us(FCH);
	(void)radiant_channel_close(FCH, T0);
	(void)radiant_channel_unassign(FCH);
	return guard;
}

/* A following slave finds its place in the pattern within a few frames, never
 * loses a frame to it, and ends with the guard a slave of a plain master has. */
ZTEST(api, test_fast_offset_tracking_slave_sees_no_guard_growth)
{
	uint32_t out_fo, out_plain, lock_k, unused;
	uint32_t g_fo, g_plain;

	k_sched_lock();
	for (uint32_t start = 0u; start < CYCLE; start += 7u) {
		g_fo = slave_run(true, true, start, 400u, &out_fo, &lock_k);
		g_plain = slave_run(false, false, start, 400u, &out_plain, &unused);
		zassert_equal(0u, out_fo, "start %u: %u frames outside the window", start, out_fo);
		zassert_equal(0u, out_plain);
		zassert_true(lock_k <= 4u, "start %u: locked only after %u frames", start, lock_k);
		zassert_equal(g_plain, g_fo, "start %u: guard %u us with offsets, %u without", start,
			      g_fo, g_plain);
	}
	k_sched_unlock();
}

/* The control the review asks for: without the option, the same slave of an
 * offset master keeps its frames only by widening its guard to the ceiling,
 * which cannot cover a 1 ms offset, so it loses frames. */
ZTEST(api, test_fast_offset_slave_without_the_option_loses_frames)
{
	uint32_t outside, unused;

	k_sched_lock();
	(void)slave_run(false, true, 3u, 200u, &outside, &unused);
	zassert_true(outside > 0u, "a slave without the option kept every offset frame");
	k_sched_unlock();
}
/* A locked slave keeps its place when a frame after a run of misses lands
 * off by the drift those periods allow (6 misses: 6 x 25 us on top of the
 * 100 us slip limit), and still starts again when a frame with no misses
 * before it lands further out than the slip limit. Unlocked shows as the
 * guard widened by the largest offset. */
ZTEST(api, test_fast_offset_lock_survives_drift_after_misses)
{
	struct radiant_channel_id id = {FDEV, FTYPE, FTT};
	radiant_time_t g0 = T0 + 100000u;
	uint32_t i;

	k_sched_lock();
	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(FCH, 0u, 0u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_id_set(FCH, FDEV, FTYPE, FTT));
	zassert_equal(RADIANT_CH_OK, radiant_channel_period_set(FCH, FPER));
	zassert_equal(RADIANT_CH_OK, radiant_channel_fast_offset_set(FCH, true));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(FCH, 0u, T0));
	radiant_channel_on_acquired(FCH, &id, g0 + off(0u));
	for (i = 1u; i <= 60u; i++) {
		radiant_channel_on_slot(FCH, g0 + i * fper_us() + off(i));
	}
	zassert_true(radiant_channel_guard_us(FCH) <= RADIANT_CHANNEL_GUARD_MAX_US,
		     "not locked after 60 clean frames");

	for (uint32_t m = 0u; m < 6u; m++, i++) {
		radiant_time_t w = radiant_channel_next_slot(FCH);

		(void)radiant_channel_on_slot_missed(FCH, w + radiant_channel_guard_us(FCH));
	}
	zassert_true(radiant_channel_guard_us(FCH) >= 200u, "window too narrow for the case");
	radiant_channel_on_slot(FCH, g0 + i * fper_us() + off(i) + 200u);
	i++;
	zassert_true(radiant_channel_guard_us(FCH) <= RADIANT_CHANNEL_GUARD_MAX_US,
		     "lock dropped by drift after 6 misses");

	/* The clock moved 200 us: the next frame on that clock, then one
	 * 300 us out with no miss before it. */
	radiant_channel_on_slot(FCH, g0 + i * fper_us() + off(i) + 200u);
	i++;
	zassert_true(radiant_channel_guard_us(FCH) <= RADIANT_CHANNEL_GUARD_MAX_US);
	radiant_channel_on_slot(FCH, g0 + i * fper_us() + off(i) + 500u);
	zassert_true(radiant_channel_guard_us(FCH) > RADIANT_CHANNEL_GUARD_MAX_US,
		     "a frame 300 us out with no misses kept the lock");

	(void)radiant_channel_close(FCH, T0);
	(void)radiant_channel_unassign(FCH);
	k_sched_unlock();
}
#endif /* CONFIG_RADIANT_FAST_SLOT_OFFSET */
