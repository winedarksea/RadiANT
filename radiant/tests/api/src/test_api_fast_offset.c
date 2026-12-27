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
	/* A transmit reported once the clock is past its slot moves neither. */
	radiant_channel_on_slot(FCH, g0 + 3u * fper_us() + off(3u));
	zassert_equal(g0 + 4u * fper_us() + off(4u), radiant_channel_next_slot(FCH));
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
		zassert_equal(m == 1u, radiant_channel_guard_us(FCH) > RADIANT_CHANNEL_GUARD_MAX_US,
			      "%u misses: the wide window is the one after two", m + 1u);
	}
	radiant_channel_on_slot(FCH, g0 + i * fper_us() + off(i) + 200u);
	i++;
	zassert_true(radiant_channel_guard_us(FCH) <= RADIANT_CHANNEL_GUARD_MAX_US,
		     "lock dropped by drift after 6 misses");

	/* The clock moved 200 us: the next frame on that clock, then one
	 * 300 us out with no miss before it. */
	radiant_channel_on_slot(FCH, g0 + i * fper_us() + off(i) + 200u);
	i++;
	zassert_true(radiant_channel_guard_us(FCH) <= RADIANT_CHANNEL_GUARD_MAX_US);
	/* two misses with a window denied in the run: no wide window */
	(void)radiant_channel_on_slot_missed(FCH, g0 + i++ * fper_us());
	(void)radiant_channel_on_slot_denied(FCH, g0 + i++ * fper_us());
	(void)radiant_channel_on_slot_missed(FCH, g0 + i++ * fper_us());
	zassert_true(radiant_channel_guard_us(FCH) <= RADIANT_CHANNEL_GUARD_MAX_US);
	radiant_channel_on_slot(FCH, g0 + i * fper_us() + off(i) + 200u);
	i++;
	radiant_channel_on_slot(FCH, g0 + i * fper_us() + off(i) + 500u);
	zassert_true(radiant_channel_guard_us(FCH) > RADIANT_CHANNEL_GUARD_MAX_US,
		     "a frame 300 us out with no misses kept the lock");

	(void)radiant_channel_close(FCH, T0);
	(void)radiant_channel_unassign(FCH);
	k_sched_unlock();
}

/* ── A master and a slave of it, on one clock ───────────────────────────── */

/* The master (FCH) hands out its slots as it does on a radio; the slave (SCH)
 * hears a frame that falls into its window, misses it otherwise, and while it
 * searches finds the next one. */
#define SCH (RADIANT_CHANNEL_COUNT - 2u)

static struct {
	uint16_t dev;
	uint32_t heard;
	uint32_t missed;
	uint32_t lost;          /* 8 in a row: it searches */
	uint32_t found;
	radiant_time_t at;      /* the master's last frame */
} pr;

static void pair_open(uint16_t dev, bool master_on, uint16_t slave_period, bool slave_on)
{
	memset(&pr, 0, sizeof(pr));
	pr.dev = dev;
	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(FCH, RADIANT_CH_TYPE_MASTER_BIT, 0u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_id_set(FCH, dev, FTYPE, FTT));
	zassert_equal(RADIANT_CH_OK, radiant_channel_period_set(FCH, FPER));
	zassert_equal(RADIANT_CH_OK, radiant_channel_fast_offset_set(FCH, master_on));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(FCH, 0u, T0));
	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(SCH, 0u, 0u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_id_set(SCH, dev, FTYPE, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_period_set(SCH, slave_period));
	zassert_equal(RADIANT_CH_OK, radiant_channel_fast_offset_set(SCH, slave_on));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(SCH, 0u, T0));
}

static void pair_close(void)
{
	(void)radiant_channel_close(SCH, T0);
	(void)radiant_channel_unassign(SCH);
	(void)radiant_channel_close(FCH, T0);
	(void)radiant_channel_unassign(FCH);
}

/* The slave's windows that end before `t`. */
static void slave_misses_until(radiant_time_t t)
{
	while (radiant_channel_state_get(SCH) == RADIANT_CH_STATE_TRACKING) {
		radiant_time_t end = radiant_channel_next_slot(SCH) + radiant_channel_guard_us(SCH);

		if (end >= t) {
			break;
		}
		pr.missed++;
		pr.lost += radiant_channel_on_slot_missed(SCH, end) ? 1u : 0u;
	}
}

/* The master's next frame. */
static void pair_slot(void)
{
	struct radiant_channel_id id = {pr.dev, FTYPE, FTT};
	radiant_time_t t = radiant_channel_next_slot(FCH);

	slave_misses_until(t);
	if (radiant_channel_state_get(SCH) != RADIANT_CH_STATE_TRACKING) {
		radiant_channel_on_acquired(SCH, &id, t);
		pr.found++;
	} else if (t + radiant_channel_guard_us(SCH) >= radiant_channel_next_slot(SCH)) {
		radiant_channel_on_slot(SCH, t);
		pr.heard++;
	} /* else: before the slave's window, a slot it does not listen to */
	radiant_channel_on_slot(FCH, t);
	pr.at = t;
}

static void pair_slots(uint32_t n)
{
	while (n-- != 0u) {
		pair_slot();
	}
}

/* The divisor, as from the app's thread `late` us after the last frame. */
static void every(uint8_t n, uint32_t late)
{
	bool moved;

	zassert_equal(RADIANT_CH_OK, radiant_channel_slot_every_set(FCH, n, pr.at + late, &moved));
}

/* A member that is commanded on its primary's channel sends one slot in 30
 * awake too, and goes back to the slots it kept before by a divisor under 30
 * (apps/equipment, eq_glue.c). A display at 8190 counts that follows it hears
 * every one of its frames, also when the member sends every slot in between:
 * the slot it kept is index 0 again, whichever slot it left from. */
ZTEST(api, test_fast_offset_display_keeps_a_member_that_wakes)
{
	uint32_t bad = 0u;

	k_sched_lock();
	for (uint32_t from = 1u; from < CYCLE; from++) {
		pair_open(FDEV, true, FPER * CYCLE, false);
		pr.at = T0;
		every(CYCLE, 500u);             /* the slot due is the kept one */
		pair_slots(10u);
		for (uint32_t round = 0u; round < 6u; round++) {
			/* a command on its own channel: every slot */
			radiant_time_t kept, due;
			uint32_t n;

			every(1u, 3u * (uint32_t)fper_us() + 500u);
			pair_slots(CYCLE * 2u + from);
			/* and back to the slot that the display waits for */
			kept = radiant_channel_grid_slot(SCH);
			due = radiant_channel_grid_slot(FCH);
			n = (uint32_t)((kept + fper_us() / 2u - due) / fper_us()) % CYCLE;
			if (n != 0u) {
				every((uint8_t)n, 500u);
				pair_slot();
			}
			every(CYCLE, 500u);
			pair_slots(10u);
		}
		if (pr.missed != 0u || pr.found != 1u) {
			bad++;
			TC_PRINT("from %u: %u missed, %u found\n", from, pr.missed, pr.found);
		}
		pair_close();
	}
	k_sched_unlock();
	zassert_equal(0u, bad, "%u of 29 places cost the display frames", bad);
}

/* The member steps aside (eq_glue_step_away()): 8 slots on, from one slot in
 * 30 by divisors of 22 and what is left. The new kept slot is index 0. */
ZTEST(api, test_fast_offset_a_kept_slot_that_moves)
{
	radiant_time_t kept;
	bool moved;

	k_sched_lock();
	fch_master_open();
	zassert_equal(RADIANT_CH_OK, radiant_channel_slot_every_set(FCH, CYCLE, T0, &moved));
	(void)send_due(0);
	kept = send_due(0);
	/* a smaller divisor takes the staged slot back: 2 slots after the last */
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_slot_every_set(FCH, 22u, kept + fper_us() + 500u, &moved));
	zassert_true(moved);
	zassert_equal(kept + 2u * fper_us(), send_due(0));
	/* the staged one is 24 on; the new kept slot is 22 + 30 on */
	zassert_equal(RADIANT_CH_OK, radiant_channel_slot_every_set(FCH, 28u, T0, &moved));
	zassert_false(moved);
	zassert_equal(kept + 24u * fper_us(), send_due(0));
	zassert_equal(RADIANT_CH_OK, radiant_channel_slot_every_set(FCH, CYCLE, T0, &moved));
	kept += 52u * fper_us();
	zassert_equal(kept, send_due(0));
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_slot_every_set(FCH, 1u, kept + fper_us() / 2u, &moved));
	for (uint32_t k = 1u; k < 2u * CYCLE; k++) {
		zassert_equal(kept + k * fper_us() + off(k), send_due(0), "slot %u", k);
	}
	fch_done();
}

/* A member that follows every slot of its primary, through standby and back,
 * at every phase of the wake: it is lost in standby, as without the offset,
 * and from the first frames after the wake it misses nothing. */
ZTEST(api, test_fast_offset_follower_through_standby_and_back)
{
	k_sched_lock();
	for (uint32_t phase = 1u; phase < CYCLE; phase++) {
		uint32_t missed[2], found[2];

		for (int on = 0; on < 2; on++) {
			pair_open(FDEV, on != 0, FPER, on != 0);
			pair_slots(200u + phase);
			zassert_equal(0u, pr.missed, "awake, %u missed", pr.missed);
			every(CYCLE, 500u);
			pair_slots(20u);
			zassert_true(pr.lost != 0u, "standby is not every slot");
			pr.missed = 0u;
			pr.found = 0u;
			every(1u, phase * (uint32_t)fper_us() - 500u);
			pair_slots(40u);
			missed[on] = pr.missed;
			found[on] = pr.found;
			zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(SCH));
			pr.missed = 0u;
			pair_slots(3000u);
			zassert_equal(0u, pr.missed, "phase %u: %u missed after the wake", phase,
				      pr.missed);
			zassert_true(radiant_channel_guard_us(SCH) <= RADIANT_CHANNEL_GUARD_MAX_US,
				     "phase %u: not locked", phase);
			pair_close();
		}
		zassert_equal(found[0], found[1], "phase %u", phase);
		zassert_true(missed[1] <= missed[0], "phase %u: %u missed, %u without", phase,
			     missed[1], missed[0]);
	}
	k_sched_unlock();
}

/* The primary goes to standby and comes back before its follower has given it
 * up (under 8 slots). The pattern starts again at the slot that standby kept, so
 * the follower's place in it is wrong, and it loses frames. The window after two
 * misses in a row reaches every place the next one can have, and that frame
 * shows that the place is wrong: half a second later it loses none, at any
 * phase. */
ZTEST(api, test_fast_offset_follower_through_a_short_standby)
{
	uint32_t stuck = 0u, runs = 0u;

	k_sched_lock();
	for (uint32_t dev = 1u; dev < 60000u; dev += 6007u) {
		for (uint32_t i = 0u; i < 210u; i++, runs++) {
			pair_open((uint16_t)dev, true, FPER, true);
			pair_slots(100u + i % CYCLE);
			every(CYCLE, 500u);
			pair_slot();
			every(1u, (1u + i / CYCLE) * (uint32_t)fper_us() + 500u);
			pair_slots(60u);
			pr.missed = 0u;
			pair_slots(1200u);
			stuck += pr.missed != 0u ? 1u : 0u;
			pair_close();
		}
	}
	k_sched_unlock();
	TC_PRINT("short standby: %u of %u runs still lose frames after 0.5 s\n", stuck, runs);
	zassert_equal(0u, stuck, "%u of %u", stuck, runs);
}

/* A lever opens at any place of the pattern and keeps the channel over several
 * presses. A press is a burst that covers the next slots of both sides. */
ZTEST(api, test_fast_offset_lever_opens_anywhere_and_keeps_the_channel)
{
	k_sched_lock();
	for (uint32_t start = 0u; start < CYCLE; start++) {
		uint16_t dev = (uint16_t)(20011u + start * 977u);

		pair_open(dev, true, FPER, true);
		for (uint32_t k = 0u; k < start; k++) {
			radiant_channel_on_slot(FCH, radiant_channel_next_slot(FCH));
		}
		pair_slots(3u);                 /* the press that opened it: at once */
		for (uint32_t press = 0u; press < 40u; press++) {
			/* 9.9 ms from the beacon answered, or 22 ms with repeats */
			radiant_time_t busy = pr.at + (press % 3u == 0u ? 22000u : 9900u);

			radiant_channel_catch_up(FCH, busy);
			radiant_channel_catch_up(SCH, busy);
			pair_slots(1u + press * 7u % 37u);
		}
		zassert_equal(0u, pr.missed, "#%u from slot %u: %u missed", dev, start, pr.missed);
		zassert_equal(1u, pr.found);
		zassert_true(radiant_channel_guard_us(SCH) <= RADIANT_CHANNEL_GUARD_MAX_US);
		pair_close();
	}
	k_sched_unlock();
}

/* A slave with the option on a master without it (a component from before, or
 * one built without it): frames an exact period apart are no proof of a place
 * in the pattern, also where offsets of it happen to be alike, so the slave
 * takes none, keeps the wide window and hears every frame. */
ZTEST(api, test_fast_offset_slave_on_a_plain_master)
{
	uint32_t slots = 0u, missed = 0u, bad = 0u, worst = 0u, sure = 0u;

	k_sched_lock();
	for (uint32_t i = 0u; i < 300u; i++) {
		pair_open((uint16_t)(1u + i * 218u), false, FPER, true);
		pair_slots(1200u);              /* 10 s */
		slots += 1200u;
		missed += pr.missed;
		worst = MAX(worst, pr.missed);
		bad += pr.missed > 120u ? 1u : 0u;
		sure += radiant_channel_guard_us(SCH) <= RADIANT_CHANNEL_GUARD_MAX_US ? 1u : 0u;
		pair_close();
	}
	k_sched_unlock();
	TC_PRINT("plain master: %u of %u slots missed, %u of 300 numbers over 10 %%, worst %u of 1200\n",
		 missed, slots, bad, worst);
	zassert_equal(0u, missed, "%u of %u", missed, slots);
	zassert_equal(0u, sure, "%u slaves took a place in a pattern that is not sent", sure);
}
#endif /* CONFIG_RADIANT_FAST_SLOT_OFFSET */
