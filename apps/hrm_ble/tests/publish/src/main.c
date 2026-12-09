/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The heart-rate node's publish path, one rule per case.
 *
 * Suite hrm_publish - the beat ring (src/hrm_beat_ring.c) feeding the module's
 * snapshot (radiant/src/sensor/radiant_sensor_hr.c): an overflowing ring drops
 * intervals and never mis-states one, and the ring wraps cleanly. The
 * snapshot's own rules, and radiant_ble_hrs_encode()'s, moved to
 * radiant/tests/sensor with the module.
 *
 * Suite hrm_pass - the sensor worker's pass order (src/hrm_sensor_pass.c),
 * alone and against the real ring and snapshot, including the loss/noise/
 * regain race.
 *
 * Time is a variable: `now` in ms, and a beat's event time is now * 1024 / 1000
 * as hrm_sensor_now_1024() computes it.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_hrs.h>
#include <radiant/radiant_sensor_hr.h>
#include "hrm_beat_ring.h"
#include "hrm_sensor_pass.h"

#define STALE_MS 3000u

static uint16_t t1024(uint32_t ms)
{
	return (uint16_t)(((uint64_t)ms * 1024u) / 1000u);
}

/* ══ ring + snapshot ═══════════════════════════════════════════════════════ */

static struct hrm_beat_ring ring;
static struct radiant_sensor_hr pub;
static uint32_t now;
static uint32_t ant_beats;    /* what main.c would add to page 0 */
static uint16_t ant_time;     /* and its event time */

static void publish_reset(void *f)
{
	ARG_UNUSED(f);
	hrm_beat_ring_init(&ring);
	radiant_sensor_hr_init(&pub, true, STALE_MS);
	now = 100000u;
	ant_beats = 0u;
	ant_time = 0u;
}

ZTEST_SUITE(hrm_publish, NULL, NULL, publish_reset, NULL, NULL);

/* main.c's hrm_node_deliver_beat(), less the profile. */
static void deliver(void *ctx, uint16_t seq, uint16_t event_time)
{
	uint16_t n;

	ARG_UNUSED(ctx);
	n = radiant_sensor_hr_beat(&pub, seq, event_time, now);
	if (n != 0u) {
		ant_beats += n;
		ant_time = event_time;
	}
}

static void drain(void)
{
	(void)hrm_beat_ring_drain(&ring, deliver, NULL);
}

/* A beat at `ms` (the sensor's instant), not yet drained. */
static void beat_at(uint32_t ms)
{
	(void)hrm_beat_ring_push(&ring, t1024(ms));
}

ZTEST(hrm_publish, test_ring_overflow_drops_rr_never_misstates)
{
	uint32_t times[1 + HRM_BEAT_RING_LEN + 3 + 1];
	unsigned int k = 0;
	uint32_t t = now;

	beat_at(t);
	times[k++] = t;
	drain();

	/* Ring length + 3 beats before the worker: 3 find the ring full. */
	/* 11 beats in 2475 ms, inside the stale window. */
	for (unsigned int i = 0; i < HRM_BEAT_RING_LEN + 3; i++) {
		t += 200u + 5u * i;
		times[k++] = t;
		zassert_equal(hrm_beat_ring_push(&ring, t1024(t)), i < HRM_BEAT_RING_LEN,
			      "beat %u", i);
	}
	now = t;
	drain();

	/* The count is exact and the event time is the newest beat's. */
	zassert_equal(ant_beats, 1 + HRM_BEAT_RING_LEN + 3);
	zassert_equal(ant_time, t1024(t));

	/* The 8 stored beats each gave their true interval; the 3 dropped ones
	 * gave none - in particular no interval spans them. */
	zassert_equal(pub.rr_count, HRM_BEAT_RING_LEN);
	for (unsigned int i = 0; i < HRM_BEAT_RING_LEN; i++) {
		zassert_equal(pub.rr[i], (uint16_t)(t1024(times[i + 1]) - t1024(times[i])));
	}
	zassert_true(pub.rr_skipped >= 3);

	/* The next beat measures from the newest one, the true interval. */
	t += 750u;
	times[k++] = t;
	beat_at(t);
	now = t;
	drain();
	zassert_equal(pub.rr_count, HRM_BEAT_RING_LEN + 1);
	zassert_equal(pub.rr[HRM_BEAT_RING_LEN],
		      (uint16_t)(t1024(times[k - 1]) - t1024(times[k - 2])));
	zassert_equal(ant_beats, 1 + HRM_BEAT_RING_LEN + 3 + 1);
}

ZTEST(hrm_publish, test_ring_wraps_cleanly)
{
	/* Many passes through the ring, one beat per pass and bursts of 1..8,
	 * with the 16-bit seq wrapping: every beat counted, every interval
	 * reported (none dropped, the ring never overflows here). */
	uint32_t total = 0;
	unsigned int burst = 1;

	radiant_sensor_hr_rate(&pub, 72, now);
	beat_at(now);
	drain();
	total = 1;
	while (total < 70000u) {
		for (unsigned int i = 0; i < burst; i++) {
			now += 400u;
			beat_at(now);
		}
		drain();
		total += burst;
		radiant_sensor_hr_rr_clear(&pub);
		burst = (burst % HRM_BEAT_RING_LEN) + 1u;
	}
	zassert_equal(ant_beats, total);
	zassert_equal(pub.rr_skipped, 0);
	zassert_equal(ant_time, t1024(now));
}

/* ══ the worker's pass order ═══════════════════════════════════════════════ */

static char ev_log[32];
static unsigned int ev_n;
static bool fake_level;
static bool level_after_drain;   /* the level flips during the drain */
static bool use_real;            /* ops feed the real ring and snapshot */

static void ev(char c)
{
	if (ev_n < sizeof(ev_log) - 1u) {
		ev_log[ev_n++] = c;
		ev_log[ev_n] = '\0';
	}
}

static bool op_level(void *ctx)
{
	ARG_UNUSED(ctx);
	return fake_level;
}

static void op_rate(void *ctx, uint8_t bpm)
{
	ARG_UNUSED(ctx);
	ev('R');
	if (use_real) {
		radiant_sensor_hr_rate(&pub, bpm, now);
	}
}

static void op_drain(void *ctx)
{
	ARG_UNUSED(ctx);
	ev('B');
	if (use_real) {
		drain();
	}
	fake_level = level_after_drain;
}

static void op_contact(void *ctx, bool detected)
{
	ARG_UNUSED(ctx);
	ev(detected ? '+' : '-');
	if (use_real) {
		radiant_sensor_hr_contact(&pub, detected, now);
	}
}

static const struct hrm_pass_ops fake_ops = {
	.level = op_level,
	.rate = op_rate,
	.drain = op_drain,
	.contact = op_contact,
};

static struct hrm_pass_state pass;

static void pass_reset(void *f)
{
	publish_reset(f);
	hrm_pass_init(&pass);
	ev_n = 0u;
	ev_log[0] = '\0';
	fake_level = true;
	level_after_drain = true;
	use_real = false;
}

ZTEST_SUITE(hrm_pass, NULL, NULL, pass_reset, NULL, NULL);

ZTEST(hrm_pass, test_plain_pass_is_rate_then_beats)
{
	hrm_pass_run(&pass, (1u << 8) | 72u, 0u, &fake_ops);
	zassert_str_equal(ev_log, "RB");
	/* No new report: no rate call. */
	hrm_pass_run(&pass, (1u << 8) | 72u, 0u, &fake_ops);
	zassert_str_equal(ev_log, "RBB");
}

ZTEST(hrm_pass, test_loss_goes_first_regain_after_drain)
{
	/* A loss and a regain both since the last pass: the loss before the
	 * beats, the regain after them. */
	hrm_pass_run(&pass, (1u << 8) | 72u, 1u, &fake_ops);
	zassert_str_equal(ev_log, "-RB+");

	/* A regain alone (its loss delivered by an earlier pass) still comes
	 * after the drain. */
	ev_n = 0u;
	fake_level = false;
	level_after_drain = false;
	hrm_pass_run(&pass, (1u << 8) | 72u, 2u, &fake_ops);
	zassert_str_equal(ev_log, "-B", "%s", ev_log);
	ev_n = 0u;
	fake_level = true;
	level_after_drain = true;
	hrm_pass_run(&pass, (1u << 8) | 72u, 2u, &fake_ops);
	zassert_str_equal(ev_log, "B+", "%s", ev_log);
}

ZTEST(hrm_pass, test_loss_seen_only_in_level_is_delivered)
{
	/* The level dropped during the drain, before the counter moved: the
	 * loss is delivered at once, and again (harmlessly) when the counter
	 * shows up. */
	level_after_drain = false;
	hrm_pass_run(&pass, 0u, 0u, &fake_ops);
	zassert_str_equal(ev_log, "B-");
	hrm_pass_run(&pass, 0u, 1u, &fake_ops);
	zassert_str_equal(ev_log, "B--B", "%s", ev_log);
}

ZTEST(hrm_pass, test_noise_beats_during_loss_make_no_rr)
{
	uint32_t rate_word = 0u;
	uint32_t losses = 0u;

	use_real = true;

	/* Normal beats with a rate. */
	for (unsigned int i = 0; i < 4; i++) {
		now += 833u;
		beat_at(now);
		rate_word = (((rate_word >> 8) + 1u) << 8) | 72u;
		hrm_pass_run(&pass, rate_word, losses, &fake_ops);
	}
	zassert_equal(pub.rr_count, 3);

	/* Pass N: the loss. */
	losses++;
	fake_level = false;
	level_after_drain = false;
	hrm_pass_run(&pass, rate_word, losses, &fake_ops);
	zassert_equal(pub.rr_count, 0);

	/* Off the skin: noise beats, then the regain - all before pass N+1. */
	now += 200u;
	beat_at(now);
	now += 190u;
	beat_at(now);
	now += 210u;
	beat_at(now);
	fake_level = true;
	level_after_drain = true;
	now += 50u;

	/* Pass N+1 drains with contact still lost, THEN applies the regain:
	 * the noise counted on ANT+ only - no interval, no rate refresh. */
	ev_n = 0u;
	hrm_pass_run(&pass, rate_word, losses, &fake_ops);
	zassert_str_equal(ev_log, "B+", "%s", ev_log);
	zassert_equal(pub.rr_count, 0, "noise produced no RR");
	zassert_equal(radiant_sensor_hr_bpm(&pub, now), 0, "noise refreshed nothing");
	zassert_equal(ant_beats, 4 + 3, "but every beat counts on ANT+");

	/* Real beats after the regain: the first is a baseline, the second
	 * an interval. */
	now += 833u;
	beat_at(now);
	hrm_pass_run(&pass, rate_word, losses, &fake_ops);
	zassert_equal(pub.rr_count, 0);
	now += 833u;
	beat_at(now);
	hrm_pass_run(&pass, rate_word, losses, &fake_ops);
	zassert_equal(pub.rr_count, 1);
}

ZTEST(hrm_pass, test_loss_and_regain_in_one_pass_drop_the_beats)
{
	use_real = true;
	radiant_sensor_hr_rate(&pub, 72, now);
	beat_at(now);
	hrm_pass_run(&pass, 0u, 0u, &fake_ops);
	now += 833u;
	beat_at(now);
	hrm_pass_run(&pass, 0u, 0u, &fake_ops);
	zassert_equal(pub.rr_count, 1);

	/* Beats, a loss and a regain all land before one pass: nobody can say
	 * which beats were on the skin, so none makes an interval. */
	now += 833u;
	beat_at(now);
	now += 833u;
	beat_at(now);
	ev_n = 0u;
	hrm_pass_run(&pass, 0u, 1u, &fake_ops);
	zassert_str_equal(ev_log, "-B+", "%s", ev_log);
	zassert_equal(pub.rr_count, 0);
	zassert_equal(ant_beats, 4);
}
