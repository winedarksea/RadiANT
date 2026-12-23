/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original clean-room work. Written against radiant_sched.h,
 * radiant_radio_hal.h, fake_radio.h and the measurements in
 * docs/evidence/spike-a-results.md and docs/evidence/spike-b-results.md. Nothing here
 * derives from sdk-ant, libant.a, or any ANT+ profile document.
 *
 * Tests for the radio schedule. radiant_sched.c is pure logic over
 * radiant_radio_hal.h, so it's fully testable with no board. Guards against
 * two expensive mistakes:
 *
 *   MERGING THAT DOES NOT MERGE - a scheduler arming one window per channel
 *   still works but loses a packet on every window overlap, at a rate that
 *   looks like the ~0.4% collision floor the bench already characterised. The
 *   merge tests assert on fake_radio_arm_count(): overlapping channels must
 *   cost ONE arm call, and the arriving frame must attribute to the right
 *   channel/filter.
 *
 *   A HARDCODED EIGHT - caps.max_filters is 8 on nRF, 2 on EFR32/RAIL. Every
 *   merge test runs at both, and every test asserts the mock rejected no arm
 *   call, which is the only way "it hardcoded 8" is visible before an EFR32
 *   exists.
 *
 * Every test also checks: the radio ends idle, and fake_radio_viol_count() is
 * zero (nothing done in a callback that would deadlock a real radio ISR).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/toolchain.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_frame.h>
#include <radiant/radiant_noise.h>
#include <radiant/radiant_sched.h>
#include <radiant/radiant_transfer.h>
#if defined(CONFIG_RADIANT_SCHED_DIAG)
#include <radiant/radiant_sched_diag.h>
#endif
#if defined(CONFIG_RADIANT_DIAG_COUNTERS)
#include <radiant/radiant_diag.h>
#endif

#include "../fake_radio.h"

/* Pinned by literal (review 2026-10-31, E1-6): the tests below derive their
 * expectations from these same macros, so without the pins an edit moves the
 * code and its test together and nothing fails. */
BUILD_ASSERT(RADIANT_SCHED_MERGE_SPAN_MAX_US == 2000u,
	     "2.19 ms turnaround bound moved");
BUILD_ASSERT(RADIANT_SCHED_DISPATCH_SLACK_US == 200u,
	     "measured dispatch slack moved");
BUILD_ASSERT(RADIANT_SCHED_SCAN_MIN_US == 1000u, "minimum scan chunk moved");

/* ---------------------------------------------------------------------------
 * Fixtures
 * ---------------------------------------------------------------------------
 */

/* Spike A's ground-truth sensor, plus 31 neighbours that differ only in the
 * device number - which is what a dongle tracking 32 sensors actually looks
 * like, and which puts a different byte in every filter. */
#define TEST_DEVNUM_BASE 0x3A00u
#define TEST_DEV_TYPE    0x0Bu
#define TEST_TRANS_TYPE  0x05u

/* The measured mean ANT+ slot period, 744 intervals over six runs
 * (docs/ant-radio-link.md). Used so the contention tests run at the rate the
 * bench actually sees rather than at a round number. */
#define TEST_PERIOD_US 249696u

/* A tracked window's half-width. The bench says a real master holds its slot to
 * well inside +/-25 us over minutes, so a few hundred microseconds is a guard
 * against our own drift and clock error, not against the master. */
#define TEST_WINDOW_US 400u

static struct radiant_rx_filter track_filter[RADIANT_SCHED_MAX_CHANNELS];
static struct radiant_rx_filter search_filter[RADIANT_SCHED_MAX_FILTERS];

static const uint8_t test_payload[8] = {
	0x10u, 0x00u, 0xFFu, 0xFFu, 0x00u, 0x00u, 0x00u, 0x00u
};

/* Ten bytes, which is exactly radiant_frame_format(TRACKING)->body_len. The mock
 * rejects a transmit whose body disagrees with its format's length rule, and it
 * is right to: a backend DMAs the bytes it was given. */
static const uint8_t test_tx_body[10] = {
	TEST_TRANS_TYPE, RADIANT_CTRL_BROADCAST,
	0x10u, 0x00u, 0xFFu, 0xFFu, 0x00u, 0x00u, 0x00u, 0x00u
};

#define TEST_LOG_MAX 128u

/* The schedule-shape helper's collector, used from on_armed(); defined with
 * the helper at the end of this file. */
#define SHAPE_PERIOD_US   246277u /* 8070 counts, the ADR 0018 rig's period */
#define SHAPE_SCAN_CH     31u
#define SHAPE_BIN_US      100u
#define SHAPE_BINS        ((SHAPE_PERIOD_US + SHAPE_BIN_US - 1u) / SHAPE_BIN_US)
#define SHAPE_PERIODS     9u
#define SHAPE_BYTES       ((SHAPE_BINS + 7u) / 8u)
static struct {
	bool           active;
	radiant_time_t origin;
	uint8_t        bins[SHAPE_PERIODS][SHAPE_BYTES];
	uint8_t        fold[SHAPE_BYTES];
} shape;
static void shape_note(radiant_time_t open, radiant_time_t close);

static struct {
	uint32_t n_rx;
	struct {
		uint8_t               ch;
		uint8_t               filter_index;
		enum radiant_radio_status status;
		radiant_time_t            t_sync;
	} rx[TEST_LOG_MAX];

	uint32_t n_tx;
	struct {
		uint8_t    ch;
		radiant_time_t t_sync;
	} tx[TEST_LOG_MAX];

	uint32_t n_done;
	struct {
		uint8_t             ch;
		enum radiant_sched_done why;
	} done[TEST_LOG_MAX];

	uint32_t n_armed;
	struct {
		uint8_t    ch;
		radiant_time_t t_open;
		radiant_time_t t_close;
	} armed[TEST_LOG_MAX];

	uint32_t ok_count[RADIANT_SCHED_MAX_CHANNELS];
	uint32_t missed_count[RADIANT_SCHED_MAX_CHANNELS];
	uint32_t aborted_count[RADIANT_SCHED_MAX_CHANNELS];
	uint32_t denied_count[RADIANT_SCHED_MAX_CHANNELS];
	/* stale_events as the last DONE_ABORTED of each channel saw it: whether
	 * the aborted operation's own terminal had already come and been
	 * dropped by the time its members were told (HAL item 5, nested). */
	uint32_t stale_at_aborted[RADIANT_SCHED_MAX_CHANNELS];
	/* Whether that DONE_ABORTED ran inside a radio callback. */
	bool     aborted_in_cb[RADIANT_SCHED_MAX_CHANNELS];

	/* Steady-state driver: re-post the next window from done(), which is
	 * what radiant_channel.c will do and the only way the round-robin fairness
	 * of the scheduler is observable at all. */
	bool       repost;
	radiant_time_t next_open[RADIANT_SCHED_MAX_CHANNELS];
	/* Period and window width of the repost; 0 = TEST_PERIOD_US and
	 * TEST_WINDOW_US, so every other test is unaffected. */
	uint32_t   repost_period_us;
	uint32_t   repost_window_us;
	/* A channel's own period, 0 = repost_period_us; and the longest run of
	 * windows it lost with none served between. */
	uint32_t   period_us[RADIANT_SCHED_MAX_CHANNELS];
	uint32_t   lost_run[RADIANT_SCHED_MAX_CHANNELS];
	uint32_t   lost_run_max[RADIANT_SCHED_MAX_CHANNELS];
	/* A channel's own RF index, 0 = the default's. */
	uint8_t    rf_index[RADIANT_SCHED_MAX_CHANNELS];

	/* Which channels repost, when only some of them are tracked. Zero means
	 * all of them, so every test predating this field is unaffected. A
	 * mixed test needs it: a standing scan gets DONE_ABORTED every time a
	 * tracked window displaces it, and reposting THAT as a tracked window
	 * would quietly convert the scan into a bounded receive mid-test. */
	uint32_t   repost_mask;

	/* Turnaround driver: post a reply this far after a received frame's
	 * t_sync, from inside the receive callback. 0 disables it. */
	uint32_t reply_after_us;
	uint8_t  reply_ch;
	/* The reply's own follow_on_us, and - from inside its transmit callback -
	 * an acknowledgement window this far after its t_sync, +/- 250 us. 0
	 * disables each. The data/ACK chain an arbitrated backend serves from
	 * one grant. */
	uint16_t reply_follow_on_us;
	uint32_t ack_window_after_us;

	uint64_t scan_listen_us;
	radiant_time_t scan_measure_end;
	uint16_t follow_on_us[RADIANT_SCHED_MAX_CHANNELS];
	/* struct radiant_sched_rx::burst_tail_us of each tracked post. */
	uint16_t burst_tail_us[RADIANT_SCHED_MAX_CHANNELS];

	/* One-shot: from inside the done() of channel tx_from_done_ch ending
	 * with tx_from_done_why, post a transmit on channel 2 1000 us out. */
	bool                    tx_from_done;
	uint8_t                 tx_from_done_ch;
	enum radiant_sched_done tx_from_done_why;

	/* 0xF7 page 9 field 3: each done() advances the simulated cycle clock
	 * this far (radiant.unit.diag on native_sim only). */
	uint32_t done_cycles;
	/* One-shot: from inside armed(), end the operation just armed with a
	 * TIMEOUT delivered at once, so its callback entry runs nested in the
	 * pass that armed it. */
	bool end_in_armed;
} log;

static void rx_req_init(struct radiant_sched_rx *r, const struct radiant_pkt_format *fmt,
			const struct radiant_rx_filter *filters, uint8_t n,
			radiant_time_t t_open, radiant_time_t t_close)
{
	memset(r, 0, sizeof(*r));
	r->fmt = fmt;
	r->rf_index = RADIANT_RF_INDEX_ANT_PLUS;
	r->filters = filters;
	r->n_filters = n;
	r->t_open = t_open;
	r->t_close = t_close;
}

/*
 * A well-formed transmit request for a channel. The address deliberately
 * comes from track_filter[ch] - a channel transmits on the address it listens
 * on - so "the scheduler passed the right address" is checkable at all.
 */
static void tx_req_init(struct radiant_sched_tx *t, uint8_t ch, radiant_time_t t_sync_at)
{
	memset(t, 0, sizeof(*t));
	t->fmt = radiant_frame_format(RADIANT_FRAME_CFG_TRACKING);
	t->rf_index = RADIANT_RF_INDEX_ANT_PLUS;
	t->power.dbm = 0;
	memcpy(t->addr, track_filter[ch].addr, sizeof(t->addr));
	t->addr_len = track_filter[ch].addr_len;
	t->body = test_tx_body;
	t->body_len = (uint8_t)sizeof(test_tx_body);
	t->t_sync_at = t_sync_at;
}

static void post_track(uint8_t ch, radiant_time_t t_open, radiant_time_t t_close)
{
	struct radiant_sched_rx r;

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING),
		    &track_filter[ch], 1u, t_open, t_close);
	r.follow_on_us = log.follow_on_us[ch];
	r.burst_tail_us = log.burst_tail_us[ch];
	if (log.rf_index[ch] != 0u) {
		r.rf_index = log.rf_index[ch];
	}
	zassert_ok(radiant_sched_request_rx(ch, &r), "channel %u", ch);
}

static void on_rx(uint8_t ch, uint8_t filter_index,
		  const struct radiant_rx_event *evt, void *user)
{
	ARG_UNUSED(user);

	if (log.n_rx < TEST_LOG_MAX) {
		log.rx[log.n_rx].ch = ch;
		log.rx[log.n_rx].filter_index = filter_index;
		log.rx[log.n_rx].status = evt->status;
		log.rx[log.n_rx].t_sync = evt->t_sync;
	}
	log.n_rx++;

	if (log.reply_after_us != 0u && evt->status == RADIANT_RADIO_STATUS_OK) {
		struct radiant_sched_tx t;

		tx_req_init(&t, log.reply_ch,
			    evt->t_sync + (radiant_time_t)log.reply_after_us);
		t.follow_on_us = log.reply_follow_on_us;
		(void)radiant_sched_request_tx(log.reply_ch, &t);
		log.reply_after_us = 0u; /* one reply per test */
	}
}

static void on_tx(uint8_t ch, const struct radiant_tx_event *evt, void *user)
{
	ARG_UNUSED(user);

	if (log.n_tx < TEST_LOG_MAX) {
		log.tx[log.n_tx].ch = ch;
		log.tx[log.n_tx].t_sync = evt->t_sync;
	}
	log.n_tx++;

	if (log.ack_window_after_us != 0u &&
	    evt->status == RADIANT_RADIO_STATUS_OK) {
		struct radiant_sched_rx r;
		radiant_time_t          mid = evt->t_sync +
				     (radiant_time_t)log.ack_window_after_us;

		rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING),
			    &track_filter[ch], 1u, mid - 250u, mid + 250u);
		(void)radiant_sched_request_rx(ch, &r);
		log.ack_window_after_us = 0u;
	}
}

static void on_done(uint8_t ch, enum radiant_sched_done why, void *user)
{
	ARG_UNUSED(user);

#if defined(CONFIG_RADIANT_DIAG_COUNTERS) && !defined(CONFIG_CPU_CORTEX_M_HAS_DWT)
	radiant_diag_cycles_sim += log.done_cycles;
#endif
	if (log.n_done < TEST_LOG_MAX) {
		log.done[log.n_done].ch = ch;
		log.done[log.n_done].why = why;
	}
	log.n_done++;

	switch (why) {
	case RADIANT_SCHED_DONE_OK:
		log.ok_count[ch]++;
		break;
	case RADIANT_SCHED_DONE_MISSED:
		log.missed_count[ch]++;
		break;
	case RADIANT_SCHED_DONE_ABORTED:
		log.aborted_count[ch]++;
		log.stale_at_aborted[ch] = radiant_sched_stats_get()->stale_events;
		log.aborted_in_cb[ch] = fake_radio_in_callback();
		break;
	case RADIANT_SCHED_DONE_DENIED:
		log.denied_count[ch]++;
		break;
	default:
		break;
	}
	if (why == RADIANT_SCHED_DONE_OK) {
		log.lost_run[ch] = 0u;
	} else if (++log.lost_run[ch] > log.lost_run_max[ch]) {
		log.lost_run_max[ch] = log.lost_run[ch];
	}

	if (log.tx_from_done && ch == log.tx_from_done_ch &&
	    why == log.tx_from_done_why) {
		struct radiant_sched_tx t;

		log.tx_from_done = false;
		tx_req_init(&t, 2u, radiant_radio_now() + 1000u);
		(void)radiant_sched_request_tx(2u, &t);
	}

	if (log.repost &&
	    (log.repost_mask == 0u ||
	     (log.repost_mask & ((uint32_t)1u << ch)) != 0u)) {
		log.next_open[ch] += (radiant_time_t)(log.period_us[ch] != 0u
							      ? log.period_us[ch]
						      : log.repost_period_us != 0u
							      ? log.repost_period_us
							      : TEST_PERIOD_US);
		post_track(ch, log.next_open[ch],
			   log.next_open[ch] +
				   (radiant_time_t)(log.repost_window_us != 0u
							    ? log.repost_window_us
							    : TEST_WINDOW_US));
	}
}

static void on_armed(uint8_t ch, radiant_time_t t_open, radiant_time_t t_close,
		     void *user)
{
	ARG_UNUSED(user);
	if (shape.active && ch == SHAPE_SCAN_CH) {
		shape_note(t_open, t_close);
	}
	if (ch == 31u) {
		radiant_time_t end = log.scan_measure_end != 0u &&
			log.scan_measure_end < t_close ? log.scan_measure_end : t_close;
		if (end > t_open) {
			log.scan_listen_us += end - t_open;
		}
	}

	if (log.n_armed < TEST_LOG_MAX) {
		log.armed[log.n_armed].ch = ch;
		log.armed[log.n_armed].t_open = t_open;
		log.armed[log.n_armed].t_close = t_close;
	}
	log.n_armed++;

	if (log.end_in_armed) {
		log.end_in_armed = false;
		zassert_ok(fake_radio_end_current(RADIANT_RADIO_STATUS_TIMEOUT));
	}
}

static const struct radiant_sched_cbs test_cbs = {
	.rx = on_rx,
	.tx = on_tx,
	.armed = on_armed,
	.done = on_done,
};

/* Build filters from the frame layer so filter and on-air frame cannot
 * disagree about byte order by construction. */
static void build_filters(void)
{
	uint32_t i;

	for (i = 0u; i < RADIANT_SCHED_MAX_CHANNELS; i++) {
		struct radiant_channel_id id = {
			.device_number = (uint16_t)(TEST_DEVNUM_BASE + i),
			.device_type = TEST_DEV_TYPE,
			.trans_type = TEST_TRANS_TYPE,
		};

		zassert_equal(5, radiant_frame_addr(RADIANT_FRAME_CFG_TRACKING,
						radiant_net_addr_ant_plus, &id,
						track_filter[i].addr,
						sizeof(track_filter[i].addr)));
		track_filter[i].addr_len = 5u;
	}

	for (i = 0u; i < RADIANT_SCHED_MAX_FILTERS; i++) {
		struct radiant_channel_id id = {
			.device_number = (uint16_t)(TEST_DEVNUM_BASE + i),
			.device_type = TEST_DEV_TYPE,
			.trans_type = TEST_TRANS_TYPE,
		};

		zassert_equal(3, radiant_frame_addr(RADIANT_FRAME_CFG_SEARCH,
						radiant_net_addr_ant_plus, &id,
						search_filter[i].addr,
						sizeof(search_filter[i].addr)));
		search_filter[i].addr_len = 3u;
	}
}

/* Put one good ANT+ frame from channel ch's device on the air at t_sync. The
 * same 15 bytes serve both the 5-byte tracking and 3-byte search windows -
 * the split belongs to the receiver, so the mock stores a byte stream. */
static void air_frame_for(uint8_t ch, radiant_time_t t_sync)
{
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t n;

	n = fake_radio_build_ant_frame(frame, (uint16_t)(TEST_DEVNUM_BASE + ch),
				       TEST_DEV_TYPE, TEST_TRANS_TYPE,
				       test_payload);
	zassert_equal(15u, n);
	zassert_ok(fake_radio_air_frame(t_sync, frame, n));
}

static void bring_up(void)
{
	zassert_ok(radiant_sched_init(&test_cbs, NULL));
	zassert_ok(radiant_radio_init(radiant_sched_radio_cbs(), NULL));
	zassert_ok(radiant_radio_enable());
}

/*
 * The end of every test; these assertions matter more than most above them.
 * rc_etime == 0 states "late arming is rejected, never silently run late" -
 * the scheduler subtracts caps.min_arm_lead_us itself. rc_einval/rc_enotsup
 * == 0 is the hardcoded-eight detector: too many filters is RADIANT_RADIO_EINVAL.
 */
static void finish(void)
{
	const struct fake_radio_stats *st = fake_radio_stats();
	uint8_t                        ch;

	log.repost = false;
	log.repost_mask = 0u;
	log.reply_after_us = 0u;
	log.reply_follow_on_us = 0u;
	log.ack_window_after_us = 0u;
	log.tx_from_done = false;
	for (ch = 0u; ch < (uint8_t)RADIANT_SCHED_MAX_CHANNELS; ch++) {
		zassert_ok(radiant_sched_cancel(ch));
	}

	zassert_true(fake_radio_is_idle(), "%s", fake_radio_busy_reason());
	zassert_equal(0u, fake_radio_viol_count(), "%s",
		      fake_radio_viol_name(fake_radio_viol(0)->code));
	zassert_equal(0u, st->rc_etime);
	/* The "core never arms inside the lead" detector. The fake refuses
	 * ETIME only inside the hardware floor (as the real backends do), so
	 * an arm between the floor and min_arm_lead_us succeeds and is counted
	 * here instead of in rc_etime. */
	zassert_equal(0u, st->arms_inside_lead);
	zassert_equal(0u, st->rc_einval);
	zassert_equal(0u, st->rc_enotsup);
	zassert_equal(0u, st->rc_estate);
}

/* Every accepted window must be finite and well ordered - RADIANT_TIME_NEVER is
 * rejected as a window edge by the HAL. */
static void assert_every_window_bounded(void)
{
	uint32_t i;

	for (i = 0u; i < fake_radio_arm_count(); i++) {
		const struct fake_radio_arm *a = fake_radio_arm(i);

		if (a == NULL || a->kind != FAKE_RADIO_ARM_RX ||
		    a->rc != RADIANT_RADIO_OK_RC) {
			continue;
		}
		zassert_not_equal(RADIANT_TIME_NEVER, a->t_close, "arm %u", i);
		zassert_true(a->t_close >= a->t_open, "arm %u", i);
	}
}

static void sched_before(void *f)
{
	ARG_UNUSED(f);
	fake_radio_reset();
	memset(&log, 0, sizeof(log));
	build_filters();
}

ZTEST_SUITE(radiant_sched, NULL, NULL, sched_before, NULL, NULL);

/* ---------------------------------------------------------------------------
 * Arming at an absolute instant
 * ---------------------------------------------------------------------------
 */

/* The window goes on the air at the requested microsecond, at an instant far
 * enough above 2^32 that a uint32_t anywhere in the path would truncate it.
 * The mock's clock origin sits one second below that boundary so every suite
 * crosses it; this test crosses it deliberately. */
ZTEST(radiant_sched, test_a_window_is_armed_at_the_requested_absolute_microsecond)
{
	const struct fake_radio_arm *a;
	radiant_time_t                   t0;
	radiant_time_t                   open;
	radiant_time_t                   close;

	bring_up();
	t0 = radiant_radio_now();
	open = t0 + 2000000u; /* two seconds: comfortably past 2^32 us */
	close = open + TEST_WINDOW_US;

	post_track(0u, open, close);
	zassert_equal(0u, fake_radio_arm_count());

	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());

	a = fake_radio_arm(0u);
	zassert_not_null(a);
	zassert_equal(FAKE_RADIO_ARM_RX, a->kind);
	zassert_equal(RADIANT_RADIO_OK_RC, a->rc);
	zassert_true(a->t_open > (radiant_time_t)0xFFFFFFFFu);
	zassert_equal(open, a->t_open);
	zassert_equal(close, a->t_close);
	zassert_equal(1u, a->n_filters);
	zassert_equal(RADIANT_RF_INDEX_ANT_PLUS, a->rf_index);
	zassert_mem_equal(a->filters[0].addr, track_filter[0].addr, 5u);

	fake_radio_advance_past_close(close);
	zassert_equal(1u, log.n_done);
	zassert_equal(RADIANT_SCHED_DONE_OK, log.done[0].why);
	zassert_equal(0u, log.done[0].ch);

	assert_every_window_bounded();
	finish();
}

/* ---------------------------------------------------------------------------
 * Merging
 * ---------------------------------------------------------------------------
 */

/*
 * THE CENTRAL TEST: overlapping tracked windows cost ONE hardware window, and
 * the arriving frame still attributes to the right channel. An unmerged
 * scheduler passes every other test here and fails only this one, showing up
 * on the bench as a fraction of a percent of extra loss, indistinguishable
 * from the collision floor.
 *
 * TWO CHANNELS, NOT THREE - hardware talking. On the 5-byte tracking format
 * the device number lives inside the address BASE, and the part has one
 * BASE0 and one BASE1, so a tracking window expresses two device numbers
 * (caps.max_addr_groups). The third channel gets its own window right after,
 * which the tail of this test checks.
 */
ZTEST(radiant_sched, test_overlapping_windows_collapse_into_one_hardware_window)
{
	const struct fake_radio_arm  *a;
	const struct radiant_sched_stats *st;
	radiant_time_t                    t0;
	radiant_time_t                    open;
	radiant_time_t                    close;
	uint8_t                       ch;

	bring_up();
	t0 = radiant_radio_now();
	open = t0 + 100000u;
	close = open + TEST_WINDOW_US;

	/* Deliberately not identical: masters whose slots have drifted apart by
	 * a few tens of microseconds, which is what overlap looks like in the
	 * field. The third is posted too, so that the group cap is exercised
	 * rather than merely respected by a test that never reaches it. */
	post_track(0u, open, close);
	post_track(1u, open + 40u, close + 40u);
	post_track(2u, open + 90u, close + 90u);

	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count(), "%u windows", fake_radio_arm_count());

	a = fake_radio_arm(0u);
	zassert_not_null(a);
	zassert_equal(RADIANT_RADIO_OK_RC, a->rc);
	zassert_equal(2u, a->n_filters, "%u filters", a->n_filters);
	/* The union of the two, not the intersection: truncating to the overlap
	 * would lose coverage for every member. */
	zassert_equal(open, a->t_open);
	zassert_equal(close + 40u, a->t_close);
	/* STOP_ON_FIRST is forbidden on a merged window and nobody asked for
	 * it here either. */
	zassert_equal(0u, a->flags & RADIANT_RX_STOP_ON_FIRST);
	for (ch = 0u; ch < 2u; ch++) {
		zassert_mem_equal(a->filters[ch].addr, track_filter[ch].addr, 5u, "ch %u", ch);
	}

	/* Channel 1's master transmits inside the shared window. */
	air_frame_for(1u, open + 100u);
	fake_radio_advance_past_close(a->t_close);

	zassert_equal(1u, log.n_rx);
	zassert_equal(1u, log.rx[0].ch);
	zassert_equal(0u, log.rx[0].filter_index);
	zassert_equal(RADIANT_RADIO_STATUS_OK, log.rx[0].status);
	zassert_equal(open + 100u, log.rx[0].t_sync);

	/* Both members are told the window ended, exactly once each. */
	for (ch = 0u; ch < 2u; ch++) {
		zassert_equal(1u, log.ok_count[ch], "channel %u", ch);
	}

	st = radiant_sched_stats_get();
	zassert_equal(1u, st->windows_armed);
	zassert_equal(2u, st->channels_windowed);
	zassert_equal(1u, st->windows_merged);
	zassert_equal(2u, st->filters_armed);

	/* AND THE THIRD CHANNEL IS NOT LOST. It was excluded by the group cap,
	 * not dropped: it gets a window of its own as soon as the radio is
	 * free. This is the assertion that separates "the scheduler respects
	 * the hardware" from "the scheduler quietly serves fewer sensors". */
	zassert_true(log.ok_count[2] + log.missed_count[2] >= 1u);

	assert_every_window_bounded();
	finish();
}

/* Windows that do not overlap are not merged. A merge rule that ignored the
 * times would pass the test above and silently widen every window, costing
 * receive current and, once the span cap bites, real coverage. */
ZTEST(radiant_sched, test_disjoint_windows_are_not_merged)
{
	radiant_time_t t0;
	radiant_time_t open;

	bring_up();
	t0 = radiant_radio_now();
	open = t0 + 100000u;

	post_track(0u, open, open + TEST_WINDOW_US);
	/* A full slot later: the same sensor rate, half a period out of phase. */
	post_track(1u, open + 120000u, open + 120000u + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(1u, fake_radio_arm(0u)->n_filters);
	zassert_equal(open + TEST_WINDOW_US, fake_radio_arm(0u)->t_close);

	/* The second window is armed on its own, from the first one's terminal
	 * callback. */
	fake_radio_advance_past_close(open + 120000u + TEST_WINDOW_US);
	zassert_equal(2u, fake_radio_arm_count());
	zassert_equal(1u, fake_radio_arm(1u)->n_filters);
	zassert_equal(open + 120000u, fake_radio_arm(1u)->t_open);
	zassert_equal(1u, log.ok_count[0]);
	zassert_equal(1u, log.ok_count[1]);
	zassert_equal(0u, radiant_sched_stats_get()->windows_merged);

	assert_every_window_bounded();
	finish();
}

/*
 * ADAPTIVE FREQUENCY'S HALF OF THE MERGE RULE (RF-7) - the price, not the
 * feature. ADR 0005 axis 5 buys frequency escape by accepting that a channel
 * leaving RF 57 leaves the merged window with it: "costs its own RX window,
 * same as a second-network channel would; only nodes that opted in pay it."
 * That cost is only paid if the scheduler REFUSES to merge across
 * frequencies - a scheduler that merged anyway would silently drop every
 * packet on the frequency it didn't arm.
 *
 * Three overlapping channels: two on RF 57, one on RF 26. The two on 57 still
 * merge; the third gets its own window.
 */
ZTEST(radiant_sched, test_an_off_57_window_never_joins_the_merged_one)
{
	const struct fake_radio_arm  *a;
	struct radiant_sched_rx       r;
	radiant_time_t                t0;
	radiant_time_t                open;
	radiant_time_t                close;

	bring_up();
	t0 = radiant_radio_now();
	open = t0 + 100000u;
	close = open + TEST_WINDOW_US;

	post_track(0u, open, close);
	post_track(1u, open + 40u, close + 40u);

	/* Same overlap, on 2426 MHz, deliberately much LONGER: it overlaps the
	 * pair above (so a frequency-blind scheduler would fold it in) and
	 * outlives them, so "costs its own RX window" is observed, not just
	 * asserted. */
	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING),
		    &track_filter[2], 1u, open + 80u, close + 40000u);
	r.rf_index = 26u;
	zassert_ok(radiant_sched_request_rx(2u, &r));

	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count(), "%u windows", fake_radio_arm_count());

	a = fake_radio_arm(0u);
	zassert_not_null(a);
	zassert_equal(RADIANT_RF_INDEX_ANT_PLUS, a->rf_index);
	zassert_equal(2u, a->n_filters, "%u filters", a->n_filters);
	zassert_equal(close + 40u, a->t_close);
	zassert_equal(1u, radiant_sched_stats_get()->windows_merged);

	/* And the off-57 channel is not lost - it is served next, on its own
	 * frequency, which is exactly what "costs its own RX window" means. */
	fake_radio_advance_past_close(close + 40000u);
	zassert_true(fake_radio_arm_count() >= 2u);
	a = fake_radio_arm(1u);
	zassert_not_null(a);
	zassert_equal(26u, a->rf_index, "RF %u", a->rf_index);
	zassert_equal(1u, a->n_filters);
	zassert_equal(1u, log.ok_count[2]);

	/* Two hardware windows for three channels: the two that share a
	 * frequency cost one between them and the third costs one on its own.
	 * That is the whole of axis 5's price, in one number. */
	zassert_equal(2u, radiant_sched_stats_get()->windows_armed);

	assert_every_window_bounded();
	finish();
}

/*
 * A backend that leaves caps.max_addr_groups at 0 is refused at init, not
 * discovered later as RADIANT_RADIO_ENOTSUP on the first merged window. There
 * is no "0 means no limit" fallback: a backend with no group constraint states
 * max_addr_groups == max_filters.
 */
ZTEST(radiant_sched, test_init_refuses_zero_max_addr_groups)
{
	fake_radio_caps_mut()->max_addr_groups = 0u;
	zassert_equal(RADIANT_RADIO_EINVAL, radiant_sched_init(&test_cbs, NULL));

	/* The same caps with the field stated are accepted. */
	fake_radio_caps_mut()->max_addr_groups =
		fake_radio_caps_mut()->max_filters;
	zassert_ok(radiant_sched_init(&test_cbs, NULL));
}

/*
 * THE MERGE IS BOUNDED BY caps.max_addr_groups, NOT caps.max_filters, ON THE
 * TRACKING FORMAT - confusing the two is the defect this test pins.
 *
 * Twelve tracked channels want the same window; the nRF preset serves TWO,
 * because the eight logical addresses are one BASE0+AP0 and seven
 * BASE1+AP1..AP7, and the tracking address's device number lives inside the
 * BASE - eight filters is eight addresses, not eight device numbers.
 *
 * This test previously asserted eight and passed, because the mock modelled
 * max_filters with no base at all; the real backend would have refused every
 * arm with RADIANT_RADIO_ENOTSUP, charged to whichever channel happened to lead.
 *
 * The ten that do not fit are reported RADIANT_SCHED_DONE_MISSED, not dropped -
 * the honest answer for a capacity limit rather than unexplained loss.
 */
ZTEST(radiant_sched, test_merging_is_bounded_by_max_addr_groups_on_tracking)
{
	radiant_time_t t0;
	radiant_time_t open;
	uint8_t    ch;

	bring_up(); /* fake_radio_reset() leaves the nRF preset */
	zassert_equal(8u, radiant_radio_caps_get()->max_filters);
	zassert_equal(2u, radiant_radio_caps_get()->max_addr_groups);

	t0 = radiant_radio_now();
	open = t0 + 100000u;
	for (ch = 0u; ch < 12u; ch++) {
		post_track(ch, open, open + TEST_WINDOW_US);
	}
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(2u, fake_radio_arm(0u)->n_filters,
		      "%u filters", fake_radio_arm(0u)->n_filters);

	fake_radio_advance_past_close(open + TEST_WINDOW_US);
	for (ch = 0u; ch < 2u; ch++) {
		zassert_equal(1u, log.ok_count[ch], "channel %u", ch);
	}
	for (ch = 2u; ch < 12u; ch++) {
		zassert_equal(1u, log.missed_count[ch], "channel %u", ch);
	}
	zassert_equal(10u, radiant_sched_stats_get()->missed);

	assert_every_window_bounded();
	finish();
}

/*
 * THE OTHER HALF: the fix costs nothing where it matters most. On the 3-byte
 * SEARCH format the address is [A6 C5 devnum_lo] - the group [A6 C5] is
 * shared by every filter, and the prefix is the device-number byte - so eight
 * search filters ride one window and the group cap never fires. Merging got
 * correct on the format the hardware constrains and stayed at eight on the
 * one the sweep's rate depends on.
 */
ZTEST(radiant_sched, test_search_filters_share_one_address_group)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;
	radiant_time_t          open;

	bring_up();
	zassert_equal(2u, radiant_radio_caps_get()->max_addr_groups);

	t0 = radiant_radio_now();
	open = t0 + 100000u;

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH),
		    search_filter, 8u, open, open + TEST_WINDOW_US);
	zassert_ok(radiant_sched_request_rx(0u, &r));
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(0u)->rc);
	zassert_equal(8u, fake_radio_arm(0u)->n_filters);

	fake_radio_advance_past_close(open + TEST_WINDOW_US);
	assert_every_window_bounded();
	finish();
}

/* Same scenario on a backend with two sync words. The only test that can
 * catch a hardcoded eight two ways: n_filters == 2, and finish() asserts the
 * mock rejected nothing (eight filters at max_filters == 2 is EINVAL). */
ZTEST(radiant_sched, test_merging_is_bounded_by_max_filters_at_two)
{
	radiant_time_t t0;
	radiant_time_t open;
	uint8_t    ch;

	fake_radio_caps_preset_rail();
	bring_up();
	zassert_equal(2u, radiant_radio_caps_get()->max_filters);

	t0 = radiant_radio_now();
	open = t0 + 100000u;
	for (ch = 0u; ch < 12u; ch++) {
		post_track(ch, open, open + TEST_WINDOW_US);
	}
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(2u, fake_radio_arm(0u)->n_filters,
		      "%u filters", fake_radio_arm(0u)->n_filters);
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(0u)->rc);

	fake_radio_advance_past_close(open + TEST_WINDOW_US);
	zassert_equal(1u, log.ok_count[0]);
	zassert_equal(1u, log.ok_count[1]);
	for (ch = 2u; ch < 12u; ch++) {
		zassert_equal(1u, log.missed_count[ch], "channel %u", ch);
	}

	assert_every_window_bounded();
	finish();
}

/* ---------------------------------------------------------------------------
 * Rule 6: sync-word separation (caps.min_filter_hamming_bits)
 *
 * A CC26x2 correlator armed with two sync words 1-3 bits apart hears neither
 * (2026-08-13 bench: 0/30 frames at 1 bit, 18/30 at 4). The fake radio refuses
 * such a window with ENOTSUP, so finish() is the guard in every test below.
 * ---------------------------------------------------------------------------
 */

/* Re-address channel ch's tracking filter. From the frame layer, as
 * build_filters() does, so the byte order cannot disagree. */
static void set_track_devnum(uint8_t ch, uint16_t devnum)
{
	struct radiant_channel_id id = {
		.device_number = devnum,
		.device_type = TEST_DEV_TYPE,
		.trans_type = TEST_TRANS_TYPE,
	};

	zassert_equal(5, radiant_frame_addr(RADIANT_FRAME_CFG_TRACKING,
					    radiant_net_addr_ant_plus, &id,
					    track_filter[ch].addr,
					    sizeof(track_filter[ch].addr)));
	track_filter[ch].addr_len = 5u;
}

/* The CC26x2 preset: two sync words, 4 bits of separation, and hw_len bytes
 * matched in hardware (3 = ti_long_match.conf, [A6 C5 devlo]; 2 = default). */
static void caps_ti_like(uint8_t hw_len)
{
	if (hw_len == 2u) {
		fake_radio_caps_preset_cc26xx(false);
	} else {
		fake_radio_caps_preset_cc26xx_long_match(false);
	}
	zassert_equal(hw_len, radiant_radio_caps_get()->addr_len_hw_max);
}

/* Two coincident tracked windows whose hardware prefixes merge or not. */
static void two_coincident(uint16_t dev0, uint16_t dev1, uint8_t hw_len,
			   uint8_t want_filters)
{
	radiant_time_t open;

	caps_ti_like(hw_len);
	set_track_devnum(0u, dev0);
	set_track_devnum(1u, dev1);
	bring_up();

	open = radiant_radio_now() + 100000u;
	post_track(0u, open, open + TEST_WINDOW_US);
	post_track(1u, open, open + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(0u)->rc);
	zassert_equal(want_filters, fake_radio_arm(0u)->n_filters,
		      "%u filters", fake_radio_arm(0u)->n_filters);

	fake_radio_advance_past_close(open + TEST_WINDOW_US);
	zassert_equal(1u, log.ok_count[0]);
	if (want_filters == 2u) {
		zassert_equal(1u, log.ok_count[1]);
	} else {
		/* Honest capacity loss, not a deaf merged window. */
		zassert_equal(1u, log.missed_count[1]);
	}

	assert_every_window_bounded();
	finish();
}

/* devnum_lo 0x00 and 0x01, one bit apart under long match: never merged. */
ZTEST(radiant_sched, test_rule6_close_sync_words_are_not_merged)
{
	two_coincident(0x1000u, 0x1001u, 3u, 1u);
}

/* devnum_lo 0x00 and 0x0F, four bits apart: merged. */
ZTEST(radiant_sched, test_rule6_four_bits_apart_merge)
{
	two_coincident(0x1000u, 0x100Fu, 3u, 2u);
}

/* Same devnum_lo, different devnum_hi: one shared sync word (distance 0), the
 * high byte matched in software. Must keep merging. */
ZTEST(radiant_sched, test_rule6_shared_sync_word_merges)
{
	two_coincident(0x1000u, 0x2000u, 3u, 2u);
}

/* The default TI build (short match): the sync word is the network address,
 * shared by every ANT+ channel, so consecutive device numbers still merge. */
ZTEST(radiant_sched, test_rule6_short_match_loses_no_merges)
{
	two_coincident(0x1000u, 0x1001u, 2u, 2u);
}

/* could_join_armed() mirrors rule 6: a close channel posted after the window
 * armed does not trigger a rebuild; a separable one does. */
ZTEST(radiant_sched, test_rule6_is_mirrored_by_the_late_join)
{
	radiant_time_t open;

	caps_ti_like(3u);
	set_track_devnum(0u, 0x1000u);
	set_track_devnum(1u, 0x1001u); /* 1 bit from channel 0 */
	/* 4 bits from channel 0 and 5 from channel 1: the rebuild may pick
	 * either of those as leader, and channel 2 must fit both. */
	set_track_devnum(2u, 0x101Eu);
	bring_up();

	open = radiant_radio_now() + 100000u;
	post_track(0u, open, open + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());

	post_track(1u, open, open + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count(), "close channel rebuilt");
	zassert_equal(0u, radiant_sched_stats_get()->replans);

	post_track(2u, open, open + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	zassert_equal(2u, fake_radio_arm_count());
	zassert_equal(1u, radiant_sched_stats_get()->replans);
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(1u)->rc);
	zassert_equal(2u, fake_radio_arm(1u)->n_filters);

	fake_radio_advance_past_close(open + TEST_WINDOW_US);
	zassert_equal(1u, log.ok_count[2]);
	/* Channels 0 and 1 are never in one window: one is served, one missed. */
	zassert_equal(1u, log.ok_count[0] + log.ok_count[1]);
	zassert_equal(1u, log.missed_count[0] + log.missed_count[1]);

	assert_every_window_bounded();
	finish();
}

/* The shared predicate itself, at the boundaries. */
ZTEST(radiant_sched, test_rule6_separable_boundaries)
{
	struct radiant_radio_caps c = { 0 };
	struct radiant_rx_filter  a = { .addr = { 0xA6, 0xC5, 0x00, 0x10, 0x78 },
					.addr_len = 5u };
	struct radiant_rx_filter  b = a;

	c.min_filter_hamming_bits = 4u;
	c.addr_len_hw_max = 3u;

	zassert_true(radiant_rx_filters_separable(&c, &a, &b), "d = 0");
	b.addr[2] = 0x01u;
	zassert_false(radiant_rx_filters_separable(&c, &a, &b), "d = 1");
	b.addr[2] = 0x07u;
	zassert_false(radiant_rx_filters_separable(&c, &a, &b), "d = 3");
	b.addr[2] = 0x0Fu;
	zassert_true(radiant_rx_filters_separable(&c, &a, &b), "d = 4");

	/* Bytes past the hardware match do not count. */
	b = a;
	b.addr[3] = 0x11u;
	zassert_true(radiant_rx_filters_separable(&c, &a, &b), "sw byte");

	/* A wild_last byte is software-matched even inside addr_len_hw_max. */
	a.addr_len = 3u;
	b = a;
	a.wild_last = true;
	b.addr[2] = 0x01u;
	zassert_true(radiant_rx_filters_separable(&c, &a, &b), "wild_last");

	/* No constraint at min 0 or 1. */
	a.wild_last = false;
	c.min_filter_hamming_bits = 0u;
	zassert_true(radiant_rx_filters_separable(&c, &a, &b), "min 0");
	c.min_filter_hamming_bits = 1u;
	zassert_true(radiant_rx_filters_separable(&c, &a, &b), "min 1");
}

/* A request for more addresses than the backend has matchers is reported once
 * and consumed, not retried forever - the scheduler must not loop on a
 * request the backend will refuse every time, a livelock inside a radio ISR
 * that fake_radio's advance budget exists to catch. */
ZTEST(radiant_sched, test_a_request_for_more_filters_than_exist_is_reported_once)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;

	fake_radio_caps_preset_rail();
	bring_up();

	t0 = radiant_radio_now();
	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), search_filter,
		    8u, t0 + 100000u, t0 + 100000u + 250000u);
	zassert_ok(radiant_sched_request_rx(4u, &r));
	zassert_ok(radiant_sched_tick());

	zassert_equal(0u, fake_radio_arm_count());
	zassert_equal(1u, log.n_done);
	zassert_equal(RADIANT_SCHED_DONE_FAILED, log.done[0].why);
	zassert_equal(4u, log.done[0].ch);
	zassert_false(radiant_sched_pending(4u));

	/* Two filters is what this part can do, and the same code path arms it. */
	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), search_filter,
		    2u, t0 + 100000u, t0 + 100000u + 250000u);
	zassert_ok(radiant_sched_request_rx(4u, &r));
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(2u, fake_radio_arm(0u)->n_filters);

	assert_every_window_bounded();
	finish();
}

/* A merged window's filter index is translated back into "channel c, filter i
 * of c's own array". radiant_search.c's devnum_lo recovery rests on this: with
 * a 3-byte search address the matched byte never reaches RAM, so a scheduler
 * passing the global index straight through would give every channel but the
 * first the wrong device number. */
ZTEST(radiant_sched, test_filter_index_is_translated_to_the_channels_own_filter)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;
	radiant_time_t          open;
	radiant_time_t          close;

	bring_up(); /* nRF: eight filters, so 4 + 2 fits in one window */
	t0 = radiant_radio_now();
	open = t0 + 100000u;
	close = open + 250000u;

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), &search_filter[0],
		    4u, open, close);
	zassert_ok(radiant_sched_request_rx(0u, &r));
	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), &search_filter[4],
		    2u, open, close);
	zassert_ok(radiant_sched_request_rx(1u, &r));
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(6u, fake_radio_arm(0u)->n_filters);

	/* Device number base+2: the third of channel 0's four filters, and the
	 * third of the merged window's six. */
	air_frame_for(2u, open + 500u);
	/* Device number base+5: the second of channel 1's two filters, and the
	 * sixth of the merged window's six. */
	air_frame_for(5u, open + 900u);
	fake_radio_advance_past_close(close);

	zassert_equal(2u, log.n_rx);
	zassert_equal(0u, log.rx[0].ch);
	zassert_equal(2u, log.rx[0].filter_index);
	zassert_equal(1u, log.rx[1].ch);
	zassert_equal(1u, log.rx[1].filter_index);

	assert_every_window_bounded();
	finish();
}

/* A channel that opens after its neighbours joins the merge on the next
 * commit rather than a channel period later - tearing down a window that has
 * not reached preamble costs nothing. Without this, merging would only ever
 * happen in the steady state a test arranges and the bench does not. */
ZTEST(radiant_sched, test_a_late_channel_joins_a_window_that_has_not_opened_yet)
{
	radiant_time_t t0;
	radiant_time_t open;

	bring_up();
	t0 = radiant_radio_now();
	open = t0 + 100000u;

	post_track(0u, open, open + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(1u, fake_radio_arm(0u)->n_filters);

	post_track(1u, open, open + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	zassert_equal(2u, fake_radio_arm_count());
	zassert_equal(2u, fake_radio_arm(1u)->n_filters);
	/* A rebuild before the window opened costs nobody anything, so channel
	 * 0 must not have been told its window ended. */
	zassert_equal(1u, radiant_sched_stats_get()->replans);
	zassert_equal(0u, radiant_sched_stats_get()->preempted);
	zassert_equal(0u, log.n_done);

	/* Rebuilding is bounded: with nothing new posted, ticking again must
	 * not tear the window down and put it back a second time. */
	zassert_ok(radiant_sched_tick());
	zassert_ok(radiant_sched_tick());
	zassert_equal(2u, fake_radio_arm_count());

	fake_radio_advance_past_close(open + TEST_WINDOW_US);
	zassert_equal(1u, log.ok_count[0]);
	zassert_equal(1u, log.ok_count[1]);

	assert_every_window_bounded();
	finish();
}

/* ---------------------------------------------------------------------------
 * The merge reach - the arm-lead exclusion radius
 * ---------------------------------------------------------------------------
 */

/*
 * A LOCKED TRACKED WINDOW, which is a different shape from TEST_WINDOW_US and
 * the difference is the whole subject of this section. Once a channel is
 * tracking, radiant_channel_guard_us() is 100 us and its window is the
 * predicted slot instant plus or minus that - 200 us wide. Two such windows
 * therefore OVERLAP only while their centres are less than 2 x guard apart,
 * and "overlap" is exactly what the merge rule used to require.
 */
#define TEST_TRACK_GUARD_US 100u

/*
 * THE ARMING LEAD THE BAND IS MEASURED AT, and it has to be set rather than
 * taken from the preset. fake_radio's nRF preset carries min_arm_lead_us = 200,
 * which is exactly 2 x the tracked guard, so on the preset alone the bad band
 * is empty and none of the three tests below could tell the old rule from the
 * new one. 328 is not a round number either: it is radiant_radio_nrf.c's
 * ARM_LEAD_US on nRF52840 with the coded PHY off (ARM_SETUP 240 + ramp 40 +
 * preamble/address 48), the largest lead any part this backend builds for
 * advertises and therefore the widest exclusion radius the scheduler has to
 * cope with. nRF54L15's 168 is NARROWER than 2 x guard, so the band is empty
 * there and the pair merges by plain overlap - which is worth knowing but is
 * not a test.
 *
 * Not restored afterwards: sched_before() calls fake_radio_reset(), which puts
 * the whole caps table back to the preset for the next test.
 */
#define TEST_NRF52840_ARM_LEAD_US 328u

static void post_tracked_slot(uint8_t ch, radiant_time_t centre)
{
	post_track(ch, centre - (radiant_time_t)TEST_TRACK_GUARD_US,
		   centre + (radiant_time_t)TEST_TRACK_GUARD_US);
}

/*
 * TWO TRACKED SLOTS 300 US APART SHARE ONE WINDOW.
 *
 * 300 us sits in the middle of the band that used to be unservable. It is more
 * than 2 x the 100 us tracked guard, so the two windows do not overlap and the
 * old rule 3 - "every member must overlap the LEADER'S OWN window" - refused to
 * merge them; and it is less than caps.min_arm_lead_us, so the second window
 * could not be armed in sequence after the first either, because by the time
 * the first window's terminal event arrives the second is already inside the
 * backend's arming lead. The later channel was reported DONE_MISSED,
 * deterministically, every period, until the two masters' crystals drifted them
 * apart: roughly 1% of slots per channel at eight sensors and exactly zero at
 * one, which is why every loss figure this project has recorded missed it.
 *
 * The discriminating assertion is ONE arm carrying TWO filters. Merging is the
 * only way to hear both inside the exclusion radius, so a scheduler that has
 * not had the reach added cannot produce that count by any other route.
 */
ZTEST(radiant_sched, test_two_tracked_slots_inside_the_arming_lead_share_one_window)
{
	const struct fake_radio_arm *a;
	radiant_time_t               t0;
	radiant_time_t               c0;
	radiant_time_t               c1;
	uint16_t                     lead;

	bring_up();
	fake_radio_caps_mut()->min_arm_lead_us = TEST_NRF52840_ARM_LEAD_US;
	lead = radiant_radio_caps_get()->min_arm_lead_us;
	zassert_true(lead > 2u * TEST_TRACK_GUARD_US, "lead %u", lead);
	zassert_true(300u > 2u * TEST_TRACK_GUARD_US && 300u < lead,
		     "guard %u lead %u", (unsigned int)TEST_TRACK_GUARD_US, lead);

	t0 = radiant_radio_now();
	c0 = t0 + 100000u;
	c1 = c0 + 300u;

	post_tracked_slot(0u, c0);
	post_tracked_slot(1u, c1);
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count(), "%u windows", fake_radio_arm_count());
	a = fake_radio_arm(0u);
	zassert_not_null(a);
	zassert_equal(RADIANT_RADIO_OK_RC, a->rc);
	zassert_equal(2u, a->n_filters, "%u filters", a->n_filters);
	/* The union covers the dead gap between them, which is what the reach
	 * costs: up to arm_lead of extra receive per merged pair per period. */
	zassert_equal(c0 - (radiant_time_t)TEST_TRACK_GUARD_US, a->t_open);
	zassert_equal(c1 + (radiant_time_t)TEST_TRACK_GUARD_US, a->t_close);

	/* The later master transmits at its own slot instant, in the part of
	 * the window that only exists because of the merge. */
	air_frame_for(1u, c1);
	fake_radio_advance_past_close(a->t_close);

	zassert_equal(1u, log.n_rx);
	zassert_equal(1u, log.rx[0].ch);
	zassert_equal(1u, log.ok_count[0]);
	zassert_equal(1u, log.ok_count[1]);
	zassert_equal(0u, radiant_sched_stats_get()->missed);
	zassert_equal(1u, radiant_sched_stats_get()->windows_merged);

	assert_every_window_bounded();
	finish();
}

/*
 * THE BAD-BAND SWEEP - the test that would have caught the original defect.
 *
 * Step the separation between two tracked slots across the whole band and
 * assert nothing is ever dropped. A single-point test at one delta is what was
 * missing: the pair-merge tests above this section all sit at delta < 2 x
 * guard, where the windows genuinely overlap, so they passed throughout.
 *
 * THE GEOMETRY, stated so the boundary is a derivation and not a magic number.
 * Write G for the tracked guard (100 us) and L for caps.min_arm_lead_us. The
 * leader's window is [c, c+2G] and the member's is [c+d, c+d+2G].
 *
 *   d <= 2G          the windows overlap; merged under the old rule too.
 *   2G < d <= 2G+L   no overlap, but the member lies within the leader's own
 *                    window extended by the merge reach L, so rule 3 takes it.
 *                    This is the band that used to be dead - under the old rule
 *                    it could neither merge (no overlap) nor be armed in
 *                    sequence, because the second window opens less than L
 *                    after the first one's terminal event.
 *   d > 2G+L         too far to merge, and it no longer has to be: the gap
 *                    between the leader's close and the member's open is
 *                    d - 2G > L, which is exactly enough to arm a second
 *                    window in sequence.
 *
 * The two conditions meet at d = 2G+L with no gap between them, which is the
 * property that makes "missed == 0 at every delta" true rather than merely
 * true-at-the-sampled-points. The step is 25 us: fine enough to land on both
 * sides of every boundary above and to put several samples inside the dead
 * band, without turning a boundary test into a loop nobody reads the output
 * of. At the lead this test sets (TEST_NRF52840_ARM_LEAD_US = 328) the
 * boundaries are 2G = 200 and 2G+L = 528, so the formerly dead band is
 * 200-528 us and the sweep's 0-600 us range covers both sides of both.
 *
 * merge_max is computed from the LIVE caps inside the loop rather than from
 * those numbers, so the assertions follow the lead if the preset or the
 * constant ever moves; the figures above are the worked example, not the test.
 */
ZTEST(radiant_sched, test_no_separation_between_two_tracked_slots_drops_a_slot)
{
	uint16_t lead;
	uint32_t delta;

	bring_up();
	fake_radio_caps_mut()->min_arm_lead_us = TEST_NRF52840_ARM_LEAD_US;
	lead = radiant_radio_caps_get()->min_arm_lead_us;

	for (delta = 0u; delta <= 600u; delta += 25u) {
		const uint32_t merge_max = (2u * TEST_TRACK_GUARD_US) + lead;
		radiant_time_t base = radiant_radio_now() + 100000u;
		uint32_t       arms_before = fake_radio_arm_count();
		uint32_t       missed_before = radiant_sched_stats_get()->missed;
		uint32_t       ok0 = log.ok_count[0];
		uint32_t       ok1 = log.ok_count[1];
		uint32_t       arms;

		post_tracked_slot(0u, base);
		post_tracked_slot(1u, base + (radiant_time_t)delta);
		zassert_ok(radiant_sched_tick());

		fake_radio_advance_past_close(base + (radiant_time_t)delta +
				      (radiant_time_t)TEST_TRACK_GUARD_US);

		zassert_equal(missed_before, radiant_sched_stats_get()->missed,
			      "delta %u us reach %u us", delta, merge_max);
		zassert_equal(ok0 + 1u, log.ok_count[0], "delta %u us", delta);
		zassert_equal(ok1 + 1u, log.ok_count[1], "delta %u us", delta);

		arms = fake_radio_arm_count() - arms_before;
		if (delta <= merge_max) {
			zassert_equal(1u, arms, "delta %u us, %u windows", delta, arms);
			zassert_equal(2u,
				      fake_radio_arm(arms_before)->n_filters,
				      "delta %u us, %u filters",
				      delta, fake_radio_arm(arms_before)->n_filters);
		} else {
			zassert_equal(2u, arms, "delta %u us, %u windows", delta, arms);
		}
	}

	assert_every_window_bounded();
	finish();
}

/*
 * AND THE RESIDUAL, recorded here rather than left to be rediscovered on a
 * bench: three tracked slots piled inside one arming lead still cost the third
 * its window. caps.max_addr_groups is 2 on nRF - seven of its eight logical
 * addresses share one BASE register and the tracking format's device number
 * lives inside that BASE - so a tracking window expresses at most two distinct
 * device numbers however wide the merge reach is.
 *
 * The reach fixes PAIRS, which is precisely the pairwise bad band the sweep
 * above walks. It does not make three-into-one fit, and the plan that
 * introduced it does not claim elimination. The third channel is told
 * DONE_MISSED, which is the honest answer for a capacity limit, and this test
 * exists so that changing it is a deliberate act.
 */
ZTEST(radiant_sched, test_three_tracked_slots_inside_one_lead_still_drop_the_third)
{
	radiant_time_t t0;
	radiant_time_t base;
	uint16_t       lead;

	bring_up();
	zassert_equal(2u, radiant_radio_caps_get()->max_addr_groups);
	fake_radio_caps_mut()->min_arm_lead_us = TEST_NRF52840_ARM_LEAD_US;
	lead = radiant_radio_caps_get()->min_arm_lead_us;
	zassert_true(300u <= (2u * TEST_TRACK_GUARD_US) + lead);

	t0 = radiant_radio_now();
	base = t0 + 100000u;
	post_tracked_slot(0u, base);
	post_tracked_slot(1u, base + 150u);
	post_tracked_slot(2u, base + 300u);
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(2u, fake_radio_arm(0u)->n_filters,
		      "%u filters", fake_radio_arm(0u)->n_filters);

	fake_radio_advance_past_close(base + 300u + TEST_TRACK_GUARD_US);

	zassert_equal(1u, log.ok_count[0]);
	zassert_equal(1u, log.ok_count[1]);
	zassert_equal(1u, log.missed_count[2]);
	zassert_equal(1u, radiant_sched_stats_get()->missed);

	assert_every_window_bounded();
	finish();
}

/* ---------------------------------------------------------------------------
 * Loser alternation (ADR 0024)
 * ---------------------------------------------------------------------------
 */

/*
 * TWO SLOTS THAT CANNOT BOTH BE HEARD TAKE TURNS LOSING.
 *
 * Channel 1 sits 300 us after channel 0 on another RF channel, so the pair can
 * neither merge (rule 1) nor be armed in sequence (300 us is inside the
 * 328 us arm lead). Earliest-first served channel 0 every period and channel 1
 * lost every one: eight in a row is RX_FAIL_GO_TO_SEARCH, a dropout made by
 * scheduling alone. That is the 2026-11-15 FE-C shape (TODO.md section 1).
 *
 * The geometry is held fixed for twelve periods: the losses must strictly
 * alternate, so neither channel ever loses two in a row, and the total cost
 * stays one slot per period. Each period's frames are on the air, so a served
 * window is a heard one.
 */
ZTEST(radiant_sched, test_two_unservable_slots_alternate_the_loser)
{
	const uint32_t periods = 12u;
	int            last_loser = -1;
	uint32_t       p;

	bring_up();
	fake_radio_caps_mut()->min_arm_lead_us = TEST_NRF52840_ARM_LEAD_US;

	for (p = 0u; p < periods; p++) {
		radiant_time_t          c0 = radiant_radio_now() + 100000u;
		radiant_time_t          c1 = c0 + 300u;
		struct radiant_sched_rx r;
		uint32_t                m0 = log.missed_count[0];
		uint32_t                m1 = log.missed_count[1];
		int                     loser;

		post_tracked_slot(0u, c0);
		rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING),
			    &track_filter[1], 1u,
			    c1 - (radiant_time_t)TEST_TRACK_GUARD_US,
			    c1 + (radiant_time_t)TEST_TRACK_GUARD_US);
		r.rf_index = 26u;
		zassert_ok(radiant_sched_request_rx(1u, &r));
		air_frame_for(0u, c0);
		zassert_ok(radiant_sched_tick());
		fake_radio_advance_to(c1 + (radiant_time_t)TEST_TRACK_GUARD_US + 1000u);

		zassert_equal(1u, (log.missed_count[0] - m0) + (log.missed_count[1] - m1),
			      "period %u: %u + %u slots lost, expected exactly one",
			      p, log.missed_count[0] - m0, log.missed_count[1] - m1);
		loser = (log.missed_count[0] != m0) ? 0 : 1;
		zassert_true(loser != last_loser,
			     "period %u: channel %d lost two contended slots in a "
			     "row; the loser must alternate", p, loser);
		last_loser = loser;
	}
	zassert_equal(periods / 2u, log.missed_count[0]);
	zassert_equal(periods / 2u, log.missed_count[1]);
	zassert_true(radiant_sched_stats_get()->turn_yields >= (periods / 2u) - 1u,
		     "%u yields", radiant_sched_stats_get()->turn_yields);

	fake_radio_air_clear();
	assert_every_window_bounded();
	finish();
}

/* ---------------------------------------------------------------------------
 * Preemption of a window that has not opened
 * ---------------------------------------------------------------------------
 */

/*
 * A COMMITTED-BUT-UNOPENED RECEIVE GIVES WAY TO ONE THAT REALLY STARTS EARLIER.
 *
 * arm_next() commits the radio early and deliberately - there is no timer of
 * our own, so an idle radio is a radio nothing wakes up to arm. The cost is
 * that a request arriving afterwards finds the radio spoken for up to a quarter
 * of a second out, and a tracked window is only 200 us wide. That is how a
 * window re-posted after a MISSED terminal (see api_sched_done() in
 * radiant/src/ant_api/radiant_ant.c) was itself reported MISSED, and eight of
 * those in a row is RX_FAIL_GO_TO_SEARCH: a ~2 s dropout with nothing wrong on
 * the air.
 *
 * The competitor is on RF 26 so that could_join_armed() cannot take it - this
 * must exercise the "cannot share, so must displace" branch of want_preempt()
 * and not the merge one, which existed already.
 *
 * Nothing had opened, so nobody is told anything: a rebuild before the first
 * bit of preamble is free, which is why it counts as a replan and not a
 * preemption.
 */
ZTEST(radiant_sched, test_an_unopened_window_gives_way_to_a_receive_that_starts_earlier)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;
	radiant_time_t          far_open;
	radiant_time_t          near_open;

	bring_up();
	t0 = radiant_radio_now();
	far_open = t0 + 250000u;   /* what arm_next() commits to, a period out */
	near_open = far_open - 50000u;

	post_track(0u, far_open, far_open + 60000u);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(far_open, fake_radio_arm(0u)->t_open);

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING),
		    &track_filter[1], 1u, near_open, near_open + 55000u);
	r.rf_index = 26u;
	zassert_ok(radiant_sched_request_rx(1u, &r));
	zassert_ok(radiant_sched_tick());

	zassert_equal(2u, fake_radio_arm_count());
	zassert_equal(near_open, fake_radio_arm(1u)->t_open);
	zassert_equal(26u, fake_radio_arm(1u)->rf_index);
	zassert_equal(1u, radiant_sched_stats_get()->replans);
	zassert_equal(0u, radiant_sched_stats_get()->preempted);
	zassert_equal(0u, log.n_done);

	/* And the displaced request is not lost - it is served after, which is
	 * the whole difference between preempting and dropping. */
	fake_radio_advance_past_close(far_open + 60000u);
	zassert_equal(1u, log.ok_count[1]);
	zassert_equal(1u, log.ok_count[0]);
	zassert_equal(0u, radiant_sched_stats_get()->missed);

	assert_every_window_bounded();
	finish();
}

/*
 * THE OTHER HALF, and the reason the branch is guarded on `s.armed_open >
 * earliest` rather than on the start times alone: once a window has opened, its
 * reception is worth more than an earlier start, and tearing it down cannot
 * give the received preamble back.
 *
 * Same geometry as the test above with one difference - the clock is moved
 * inside the armed window first - so the only thing that can change the outcome
 * is the openness. The competitor's t_start is behind us and its t_end is not,
 * which is the one arrangement in which a request genuinely starts earlier than
 * an OPEN window: anything else is expired by pass_step() before want_preempt()
 * is ever consulted.
 *
 * The cost is stated as an assertion rather than left implicit: the earlier
 * request loses its window entirely (DONE_MISSED), because by the time the open
 * window ends there is no longer room to arm it. That is the trade being made,
 * and it is the right way round.
 */
ZTEST(radiant_sched, test_an_open_window_is_not_torn_down_for_a_receive_that_starts_earlier)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;
	radiant_time_t          open;

	bring_up();
	t0 = radiant_radio_now();
	open = t0 + 100000u;

	post_track(0u, open, open + 60000u);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());

	/* Open and listening. */
	fake_radio_advance_to(open + 1000u);
	zassert_equal(1u, fake_radio_arm_count());

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING),
		    &track_filter[1], 1u, open - 5000u, open + 50000u);
	r.rf_index = 26u;
	zassert_ok(radiant_sched_request_rx(1u, &r));
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(0u, radiant_sched_stats_get()->preempted);
	zassert_equal(0u, log.aborted_count[0]);

	fake_radio_advance_past_close(open + 60000u);
	zassert_equal(1u, log.ok_count[0]);
	zassert_equal(1u, log.missed_count[1]);

	assert_every_window_bounded();
	finish();
}

/* ---------------------------------------------------------------------------
 * 32 channels
 * ---------------------------------------------------------------------------
 */

/*
 * THIRTY-TWO CHANNELS CONTENDING FOR THE SAME INSTANT, ON THE BACKEND WITH TWO
 * MATCHERS - every one gets served. Worst case the module is sized for: 32 is
 * the serial protocol's ceiling, 2 is the smallest max_filters any planned
 * backend has, so only two per slot and thirty are turned away each round. A
 * scheduler that always picked the lowest-numbered pending channel would
 * starve channel 2 forever and every other test here would still pass.
 *
 * Channels re-post from done() at the measured 249,696 us slot period (what
 * radiant_channel.c will do), the only way the rotation is observable.
 */
ZTEST(radiant_sched, test_thirty_two_contending_channels_are_all_served)
{
	radiant_time_t base;
	uint32_t   cycles = 19u;
	uint8_t    ch;

	fake_radio_caps_preset_rail();
	bring_up();

	base = radiant_radio_now() + 100000u;
	log.repost = true;
	for (ch = 0u; ch < (uint8_t)RADIANT_SCHED_MAX_CHANNELS; ch++) {
		log.next_open[ch] = base;
		post_track(ch, base, base + TEST_WINDOW_US);
	}
	zassert_ok(radiant_sched_tick());

	fake_radio_advance_to(base + (radiant_time_t)cycles * TEST_PERIOD_US + 1000u);

	for (ch = 0u; ch < (uint8_t)RADIANT_SCHED_MAX_CHANNELS; ch++) {
		zassert_true(log.ok_count[ch] >= 1u, "channel %u, %u slots", ch, cycles);
	}
	/* Two per slot and no more, because that is what the part has. */
	zassert_equal(2u * radiant_sched_stats_get()->windows_armed,
		      radiant_sched_stats_get()->channels_windowed);
	zassert_equal(radiant_sched_stats_get()->windows_armed,
		      radiant_sched_stats_get()->windows_merged);

	assert_every_window_bounded();
	finish();
}

/*
 * The same thirty-two channels on the nRF preset - also TWO here, which is
 * the point of running it both ways. The presets used to differ (RAIL two,
 * nRF eight) as an artefact of the mock, not the parts: RAIL fits two because
 * it has two sync words, nRF fits two because seven of its eight logical
 * addresses share a BASE register and a tracked address carries the device
 * number inside it. Same answer, different reasons - now separated as
 * caps.max_filters and caps.max_addr_groups.
 *
 * The real cost: 32 tracked sensors need sixteen windows per slot, not four.
 * ADR 0005's "32 sensors do not cost 32 windows" survives (merging still
 * halves it) but was originally measured against a mock modelling a radio
 * nobody has.
 */
ZTEST(radiant_sched, test_thirty_two_tracked_channels_merge_two_at_a_time_on_nrf)
{
	radiant_time_t base;
	uint32_t   cycles = 19u;
	uint8_t    ch;

	bring_up();
	zassert_equal(8u, radiant_radio_caps_get()->max_filters);
	zassert_equal(2u, radiant_radio_caps_get()->max_addr_groups);

	base = radiant_radio_now() + 100000u;
	log.repost = true;
	for (ch = 0u; ch < (uint8_t)RADIANT_SCHED_MAX_CHANNELS; ch++) {
		log.next_open[ch] = base;
		post_track(ch, base, base + TEST_WINDOW_US);
	}
	zassert_ok(radiant_sched_tick());

	fake_radio_advance_to(base + (radiant_time_t)cycles * TEST_PERIOD_US + 1000u);

	for (ch = 0u; ch < (uint8_t)RADIANT_SCHED_MAX_CHANNELS; ch++) {
		zassert_true(log.ok_count[ch] >= 1u, "channel %u, %u slots", ch, cycles);
	}
	zassert_equal(2u * radiant_sched_stats_get()->windows_armed,
		      radiant_sched_stats_get()->channels_windowed);

	assert_every_window_bounded();
	finish();
}

/* ---------------------------------------------------------------------------
 * Deadlines
 * ---------------------------------------------------------------------------
 */

/*
 * A request that can no longer be honoured is refused by the scheduler, not
 * offered to the backend and refused there. caps.min_arm_lead_us is the slack
 * budget; the HAL never silently runs late (RADIANT_RADIO_ETIME), so the correct
 * behaviour is "never provoke it" - fake_radio must record no arm call at
 * all. The transmit boundary is tested to the microsecond because t_sync
 * cannot be nudged: a late frame lands in the next slot.
 */
ZTEST(radiant_sched, test_an_unreachable_deadline_is_refused_rather_than_run_late)
{
	struct radiant_sched_tx t;
	radiant_time_t          t0;
	uint16_t            lead;

	bring_up();
	t0 = radiant_radio_now();
	lead = radiant_radio_caps_get()->min_arm_lead_us;
	zassert_true(lead > 1u);

	/* A receive window that closed before we got here. */
	post_track(0u, t0 - 1000u, t0 - 500u);
	zassert_ok(radiant_sched_tick());
	zassert_equal(0u, fake_radio_arm_count());
	zassert_equal(1u, log.missed_count[0]);
	zassert_false(radiant_sched_pending(0u));

	/* One microsecond inside the arming lead: not transmitted at all. */
	tx_req_init(&t, 1u, t0 + (radiant_time_t)lead - 1u);
	zassert_ok(radiant_sched_request_tx(1u, &t));
	zassert_ok(radiant_sched_tick());
	zassert_equal(0u, fake_radio_arm_count());
	zassert_equal(1u, log.missed_count[1]);

	/* Exactly on the boundary: transmitted, and at the instant asked for. */
	tx_req_init(&t, 2u, t0 + (radiant_time_t)lead);
	zassert_ok(radiant_sched_request_tx(2u, &t));
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(FAKE_RADIO_ARM_TX, fake_radio_arm(0u)->kind);
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(0u)->rc);
	zassert_equal(t.t_sync_at, fake_radio_arm(0u)->t_sync_at);

	/* AND IT WENT OUT ADDRESSED TO CHANNEL 2, not channel 1 whose transmit
	 * was refused above. On the nRF backend TXADDRESS is an index into
	 * BASE/PREFIX registers some earlier operation loaded, so a scheduler
	 * that forwarded no address would emit a well-formed frame carrying
	 * the previous channel's device number, invisibly. */
	zassert_equal(5u, fake_radio_arm(0u)->addr_len);
	zassert_mem_equal(fake_radio_arm(0u)->addr, track_filter[2].addr, 5u);

	fake_radio_advance_past_tx(t.t_sync_at);
	zassert_equal(1u, log.n_tx);
	zassert_equal(2u, log.tx[0].ch);
	zassert_equal(t.t_sync_at, log.tx[0].t_sync);
	zassert_equal(1u, log.ok_count[2]);

	assert_every_window_bounded();
	finish();
}

/* A window still open when a transmit must be armed is truncated, not
 * abandoned and not allowed to overrun. One radio: the receive tail is worth
 * less than an exact-instant transmit, so the scheduler gives up exactly
 * caps.min_arm_lead_us, dispatch slack, and the window's own frame tail. */
ZTEST(radiant_sched, test_a_window_is_truncated_to_clear_a_transmit_deadline)
{
	struct radiant_sched_tx t;
	radiant_time_t          t0;
	radiant_time_t          open;
	radiant_time_t          tx_at;
	uint16_t            lead;

	bring_up();
	t0 = radiant_radio_now();
	lead = radiant_radio_caps_get()->min_arm_lead_us;
	open = t0 + 100000u;
	tx_at = open + 5000u;

	/* A window that wants to stay open well past the transmit. */
	post_track(0u, open, open + 50000u);

	tx_req_init(&t, 1u, tx_at);
	zassert_ok(radiant_sched_request_tx(1u, &t));

	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(FAKE_RADIO_ARM_RX, fake_radio_arm(0u)->kind);
	zassert_equal(open, fake_radio_arm(0u)->t_open);
	/* lead AND this window's own tail: a frame whose t_sync lands at
	 * t_close still has its body to deliver, and a transmit's t_sync cannot
	 * slip to wait for it. */
	zassert_equal(tx_at - (radiant_time_t)lead - RADIANT_SCHED_DISPATCH_SLACK_US -
			      (radiant_time_t)radiant_frame_tail_us(
				      radiant_frame_format(
					      RADIANT_FRAME_CFG_TRACKING)) -
			      (radiant_time_t)
				      radiant_radio_caps_get()->rx_close_hold_us,
		      fake_radio_arm(0u)->t_close);
	/* Measure the reception cost, including an actual frame in the newly
	 * sacrificed 200 us. The earlier frame survives; the later one does not.
	 * Keep them a full frame apart so this is not a simulated collision. */
	radiant_time_t cut = fake_radio_arm(0u)->t_close;
	air_frame_for(0u, cut - 1u);
	air_frame_for(0u, cut + 150u);

	fake_radio_advance_past_tx(tx_at);
	zassert_equal(2u, fake_radio_arm_count());
	zassert_equal(FAKE_RADIO_ARM_TX, fake_radio_arm(1u)->kind);
	zassert_equal(tx_at, fake_radio_arm(1u)->t_sync_at);
	zassert_equal(1u, log.n_tx);
	zassert_equal(tx_at, log.tx[0].t_sync);
	zassert_equal(1u, log.n_rx);
	printk("timing-cost: tracked RX gives up %u us before TX; deadline unchanged\n",
	       RADIANT_SCHED_DISPATCH_SLACK_US);

	assert_every_window_bounded();
	finish();
}

/*
 * A reply that falls due inside an armed window takes the radio. This is the
 * turnaround, the tightest deadline in the link layer: a tracking channel
 * that hears acknowledged data owes a full 8-byte reply ~1.55 ms later
 * (docs/evidence/spike-b-results.md). The request arrives from inside the
 * receive callback of the still-armed window, so only preemption can serve
 * it, and it also produces an ABORTED terminal (with no fault injection),
 * delivered nested inside the abort, that the scheduler must recognise as the
 * dead window's rather than let it end anything.
 */
ZTEST(radiant_sched, test_a_reply_preempts_the_window_it_was_heard_in)
{
	radiant_time_t t0;
	radiant_time_t open;
	radiant_time_t heard_at;

	bring_up();
	t0 = radiant_radio_now();
	open = t0 + 100000u;
	heard_at = open + 1000u;

	/* Two channels sharing one long window; channel 1 will owe a reply. */
	post_track(0u, open, open + 50000u);
	post_track(1u, open, open + 50000u);
	zassert_ok(radiant_sched_tick());
	zassert_equal(2u, fake_radio_arm(0u)->n_filters);

	/* Measured: data packet -> the receiver's acknowledgement, 1559-1567 us,
	 * two runs, n=161. */
	log.reply_after_us = 1559u;
	log.reply_ch = 1u;
	air_frame_for(1u, heard_at);

	fake_radio_advance_past_frame(heard_at);
	fake_radio_advance_past_tx(heard_at + 1559u);

	zassert_equal(1u, log.n_rx);
	zassert_equal(1u, log.rx[0].ch);

	zassert_equal(2u, fake_radio_arm_count());
	zassert_equal(FAKE_RADIO_ARM_TX, fake_radio_arm(1u)->kind);
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(1u)->rc);
	zassert_equal(heard_at + 1559u, fake_radio_arm(1u)->t_sync_at);
	zassert_true(fake_radio_arm(1u)->from_callback);

	zassert_equal(1u, log.n_tx);
	zassert_equal(1u, log.tx[0].ch);
	zassert_equal(heard_at + 1559u, log.tx[0].t_sync);

	/* Channel 0 shared the window and is told it ended early, so that it
	 * re-predicts instead of assuming its window ran. One radio; a reply
	 * that is already owed outranks the rest of a window. */
	zassert_equal(1u, log.aborted_count[0]);

	/* The aborted window's terminal event arrived nested inside the abort,
	 * after the window was retired and before the transmit was armed
	 * (HAL item 5). It carried the dead op id and changed nothing. */
	zassert_equal(1u, radiant_sched_stats_get()->stale_events);
	zassert_equal(1u, radiant_sched_stats_get()->tx_armed);

	assert_every_window_bounded();
	finish();
}

/*
 * HAL item 5: radiant_radio_abort() from inside a callback delivers the
 * aborted operation's terminal nested, before abort returns. The preemption
 * above is that case: the owner's receive callback posts the reply, and the
 * pass at that callback's tail aborts the window it is running in. The
 * window is retired (s.armed_op cleared) before the abort, so the nested
 * ABORTED is a stale event, dropped before the members are told, and it
 * ends nothing: one DONE_ABORTED for the window, and the reply's own end.
 */
ZTEST(radiant_sched, test_a_nested_abort_terminal_is_stale_and_ends_nothing)
{
	radiant_time_t open;
	radiant_time_t heard_at;
	uint32_t       i;
	uint32_t       done_ch0 = 0u;
	uint32_t       done_ch1 = 0u;

	bring_up();
	open = radiant_radio_now() + 100000u;
	heard_at = open + 1000u;

	post_track(0u, open, open + 50000u);
	post_track(1u, open, open + 50000u);
	zassert_ok(radiant_sched_tick());

	log.reply_after_us = 1559u;
	log.reply_ch = 1u;
	air_frame_for(1u, heard_at);
	fake_radio_advance_past_frame(heard_at);
	fake_radio_advance_past_tx(heard_at + 1559u);

	zassert_equal(1u, log.aborted_count[0]);
	zassert_true(log.aborted_in_cb[0]);
	zassert_equal(1u, log.stale_at_aborted[0],
		      "the aborted window's terminal had not arrived when its "
		      "members were told: it was deferred, not nested");
	zassert_equal(1u, radiant_sched_stats_get()->stale_events);
	zassert_equal(1u, radiant_sched_stats_get()->tx_armed);
	zassert_equal(1u, log.n_tx);

	/* No double end: channel 0 once (its window), channel 1 once (the
	 * reply; it was a member of the aborted window too, but its own
	 * request was replaced, not ended). */
	for (i = 0u; i < MIN(log.n_done, (uint32_t)TEST_LOG_MAX); i++) {
		if (log.done[i].ch == 0u) {
			done_ch0++;
		} else if (log.done[i].ch == 1u) {
			done_ch1++;
		}
	}
	zassert_equal(1u, done_ch0, "channel 0 ended %u times", done_ch0);
	zassert_equal(1u, done_ch1, "channel 1 ended %u times", done_ch1);
	zassert_equal(1u, log.ok_count[1]);

	assert_every_window_bounded();
	finish();
}

/* The same displacement, driven from thread context, to exercise the
 * preemption path itself rather than the incidental abort of replacing a
 * channel's own in-flight request. The clock is moved INTO the window first:
 * an unopened window rebuilds for free, but an already-listening one loses
 * its tail and its members must be told. */
ZTEST(radiant_sched, test_a_transmit_deadline_displaces_an_armed_window)
{
	struct radiant_sched_tx t;
	radiant_time_t          t0;
	radiant_time_t          open;

	bring_up();
	t0 = radiant_radio_now();
	open = t0 + 100000u;

	post_track(0u, open, open + 50000u);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());

	/* The window is now open and listening. */
	fake_radio_advance_to(open + 1000u);
	zassert_equal(1u, fake_radio_arm_count());

	tx_req_init(&t, 2u, open + 20000u); /* inside the armed window */
	zassert_ok(radiant_sched_request_tx(2u, &t));
	zassert_ok(radiant_sched_tick());

	zassert_equal(2u, fake_radio_arm_count());
	zassert_equal(FAKE_RADIO_ARM_TX, fake_radio_arm(1u)->kind);
	zassert_equal(1u, radiant_sched_stats_get()->preempted);
	zassert_equal(0u, radiant_sched_stats_get()->replans);
	zassert_equal(1u, log.aborted_count[0]);
	zassert_equal(1u, radiant_sched_stats_get()->stale_events);

	fake_radio_advance_past_tx(t.t_sync_at);
	zassert_equal(1u, log.n_tx);
	zassert_equal(t.t_sync_at, log.tx[0].t_sync);

	assert_every_window_bounded();
	finish();
}

/* ---------------------------------------------------------------------------
 * Late events
 * ---------------------------------------------------------------------------
 */

/* An event carrying the id of an already-ended operation changes nothing. On
 * real hardware the frame was in the receiver's pipeline when the window
 * ended, so the event arrives late; the op id exists to catch it, preventing
 * a frame routed to the wrong channel or a terminal counted twice. */
ZTEST(radiant_sched, test_a_dead_operations_late_event_changes_nothing)
{
	struct fake_radio_air air;
	radiant_time_t            t0;
	radiant_time_t            open;
	radiant_time_t            close;
	uint32_t              dead_op;
	uint8_t               frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t               n;

	bring_up();
	t0 = radiant_radio_now();
	open = t0 + 100000u;
	close = open + TEST_WINDOW_US;

	post_track(0u, open, close);
	zassert_ok(radiant_sched_tick());
	dead_op = fake_radio_arm(0u)->op;
	zassert_not_equal(0u, dead_op);

	fake_radio_advance_past_close(close);
	zassert_equal(1u, log.n_done);
	zassert_equal(0u, log.n_rx);

	/* Something else is armed by the time the straggler arrives, so a
	 * scheduler that ignored the op id would route the frame into it. */
	post_track(1u, close + 100000u, close + 100000u + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	zassert_equal(2u, fake_radio_arm_count());

	n = fake_radio_build_ant_frame(frame, TEST_DEVNUM_BASE, TEST_DEV_TYPE,
				       TEST_TRANS_TYPE, test_payload);
	fake_radio_air_init(&air);
	air.t_sync = close;
	air.len = n;
	memcpy(air.bytes, frame, n);
	zassert_ok(fake_radio_inject_late_rx(dead_op, &air, 0u));
	zassert_ok(fake_radio_inject_late_tx(dead_op, RADIANT_RADIO_STATUS_OK));

	zassert_equal(0u, log.n_rx);
	zassert_equal(0u, log.n_tx);
	zassert_equal(1u, log.n_done);
	zassert_equal(2u, radiant_sched_stats_get()->stale_events);

	/* The live window is untouched and still runs to its own end. */
	zassert_equal(2u, fake_radio_arm_count());
	fake_radio_advance_past_close(close + 100000u + TEST_WINDOW_US);
	zassert_equal(1u, log.ok_count[1]);

	assert_every_window_bounded();
	finish();
}

/* ---------------------------------------------------------------------------
 * Background scan
 * ---------------------------------------------------------------------------
 */

/* RADIANT_TIME_NEVER is not a valid window edge, so "receive until I say stop" is
 * a chain of bounded windows this module re-arms (that translation lives
 * nowhere else in radiant). Also checks the two properties that make it a
 * *background* scan: it fills the gap ahead of a tracked window, and gets out
 * of the way exactly when that window needs the radio. */
ZTEST(radiant_sched, test_a_continuous_request_becomes_a_chain_of_bounded_windows)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;
	radiant_time_t          tracked_at;
	uint16_t            lead;
	uint32_t            i;
	uint32_t            chunks_before;

	bring_up();
	t0 = radiant_radio_now();
	lead = radiant_radio_caps_get()->min_arm_lead_us;

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), search_filter,
		    8u, t0, RADIANT_TIME_NEVER);
	r.chunk_us = 50000u;
	zassert_ok(radiant_sched_request_rx(31u, &r));
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(t0 + (radiant_time_t)lead, fake_radio_arm(0u)->t_open);
	zassert_equal(t0 + (radiant_time_t)lead + 50000u, fake_radio_arm(0u)->t_close);
	zassert_equal(8u, fake_radio_arm(0u)->n_filters);
	zassert_equal(0u, fake_radio_arm(0u)->flags & RADIANT_RX_STOP_ON_FIRST);

	/* Four chunks of 50 ms, re-armed from each other's terminal event. */
	fake_radio_advance_to(t0 + 190000u);
	zassert_true(fake_radio_arm_count() >= 4u, "%u windows", fake_radio_arm_count());
	zassert_equal(fake_radio_arm_count(),
		      radiant_sched_stats_get()->scan_chunks);
	zassert_true(radiant_sched_pending(31u));
	for (i = 0u; i < fake_radio_arm_count(); i++) {
		zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(i)->rc);
	}

	/* Now a tracked channel wants the radio. The scan must not be cut short
	 * for a window that is still a long way off... */
	tracked_at = radiant_radio_now() + 200000u;
	chunks_before = fake_radio_arm_count();
	post_track(0u, tracked_at, tracked_at + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	zassert_equal(chunks_before, fake_radio_arm_count());

	/* ...and the tracked window must nonetheless be served on time, with
	 * the scan filling what is left of the gap. */
	fake_radio_advance_past_close(tracked_at + TEST_WINDOW_US);
	zassert_equal(1u, log.ok_count[0]);
	zassert_true(radiant_sched_stats_get()->scan_chunks > chunks_before);

	assert_every_window_bounded();
	finish();
}

/* A scan chunk is reported with the bounds it ACTUALLY got, not the ones
 * requested - the whole reason armed() exists. A wildcard sweep credits its
 * dwell in listening time; told only what it proposed, a 60 ms chunk would be
 * credited as the 250 ms asked for, and "certain within one sweep" would
 * quietly become "certain within four". */
ZTEST(radiant_sched, test_a_scan_chunk_is_reported_with_the_bounds_it_got)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;
	radiant_time_t          tracked_at;
	uint16_t            lead;

	bring_up();
	t0 = radiant_radio_now();
	lead = radiant_radio_caps_get()->min_arm_lead_us;

	/* The tracked window first, so the gap ahead of it is known before the
	 * scan is ever armed. */
	tracked_at = t0 + 60000u;
	post_track(0u, tracked_at, tracked_at + TEST_WINDOW_US);

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), search_filter,
		    8u, t0, RADIANT_TIME_NEVER);
	r.chunk_us = 250000u;
	zassert_ok(radiant_sched_request_rx(31u, &r));
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, log.n_armed, "%u arms", log.n_armed);
	zassert_equal(31u, log.armed[0].ch);
	zassert_equal(t0 + (radiant_time_t)lead, log.armed[0].t_open);
	/* lead AND the chunk's own tail: t_close bounds a t_sync, so the
	 * receiver is still on for a body and CRC after it - see
	 * test_a_truncated_scan_leaves_room_for_the_chunks_own_tail. */
	zassert_equal(tracked_at - (radiant_time_t)lead - RADIANT_SCHED_DISPATCH_SLACK_US -
			      (radiant_time_t)radiant_frame_tail_us(
				      radiant_frame_format(
					      RADIANT_FRAME_CFG_SEARCH)) -
			      (radiant_time_t)
				      radiant_radio_caps_get()->rx_close_hold_us,
		      log.armed[0].t_close);

	/* A bounded window is reported too, on the same terms. */
	fake_radio_advance_past_close(tracked_at + TEST_WINDOW_US);
	zassert_true(log.n_armed >= 2u);
	zassert_equal(0u, log.armed[1].ch);
	zassert_equal(tracked_at, log.armed[1].t_open);
	zassert_equal(tracked_at + (radiant_time_t)TEST_WINDOW_US,
		      log.armed[1].t_close);

	assert_every_window_bounded();
	finish();
}

/* A scan chunk displaced by a tracked window that turned up after arming is
 * REPORTED, and the request survives. Both halves pull opposite ways: the
 * request must survive or a scan would be consumed by the first tracked
 * channel to want the radio, but an unreported chunk would leave a
 * dwell-crediting sweep believing it listened when it did not. */
ZTEST(radiant_sched, test_a_displaced_scan_chunk_is_reported_and_stays_live)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;
	radiant_time_t          tracked_at;

	bring_up();
	t0 = radiant_radio_now();

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), search_filter,
		    8u, t0, RADIANT_TIME_NEVER);
	r.chunk_us = 250000u;
	zassert_ok(radiant_sched_request_rx(31u, &r));
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());

	/* Open and listening, with nothing else pending: the chunk got the
	 * whole 250 ms it asked for. */
	fake_radio_advance(20000u);
	zassert_equal(0u, log.n_done);

	/* Now a tracked window turns up inside it. */
	tracked_at = radiant_radio_now() + 30000u;
	post_track(0u, tracked_at, tracked_at + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, log.aborted_count[31]);
	zassert_true(radiant_sched_pending(31u));

	fake_radio_advance_past_close(tracked_at + TEST_WINDOW_US);
	zassert_equal(1u, log.ok_count[0]);
	zassert_true(radiant_sched_pending(31u));

	assert_every_window_bounded();
	finish();
}

/*
 * A SENSOR TRACKED ALONGSIDE A SEARCH KEEPS EVERY SLOT, OVER MANY PERIODS.
 *
 * test_a_displaced_scan_chunk_is_reported_and_stays_live proves ONE tracked
 * window displaces a running chunk. That is not the same claim as this one,
 * and the difference is what a real session lives in: the scan re-arms from
 * its own terminal callback, so displacement happens again every period, and
 * "the scan yields" has to hold for the whole ride rather than once.
 *
 * Measured on real hardware first, which is why the numbers here are not round
 * ones. In captures/zwift-20260818-160751.pcap a power meter on channel 1 was
 * tracking cleanly at 8182/32768 s when the heart-rate strap on channel 2 was
 * switched off. Eight missed slots later channel 2 went to search
 * (EVENT_RX_FAIL_GO_TO_SEARCH, t=159.259) and channel 1 - which was still on
 * the air, still at full signal - immediately began losing EVERY OTHER SLOT:
 *
 *     157.798 .. 159.546   8 consecutive slots, no loss     (ch2 already
 *                                                            silent since
 *                                                            157.289)
 *     159.796 .. 163.541   OK FAIL OK FAIL OK FAIL ...      (ch2 searching)
 *
 * 10.6% loss before, 44.4% after, and the transition tracks ch2's change of
 * STATE rather than its going off the air 2.3 s earlier. So this is not RF.
 *
 * The suspected mechanism is the chunk ceiling: the sweep asks for the dwell
 * still owed to the current address set, up to RADIANT_SEARCH_DWELL_DEFAULT_US
 * (260 ms), which is LONGER than the 249.696 ms slot period. If a chunk is
 * ever armed without being truncated in front of the next tracked window it
 * swallows that window whole; the window is reported MISSED, re-posted, and
 * wins the next pass - which is exactly the alternation above.
 *
 * chunk_us is therefore deliberately 260000 here and the period is the
 * measured one. Asserting on ok_count is the point: a scheduler that armed the
 * window late, or not at all, reports MISSED, which is the RX_FAIL the host
 * sees.
 */
ZTEST(radiant_sched, test_a_tracked_channel_keeps_every_slot_under_a_search)
{
	struct radiant_sched_rx r;
	radiant_time_t          base;
	uint8_t                 frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t                 n;
	const uint32_t          cycles = 20u;

	bring_up();

	base = radiant_radio_now() + 100000u;

	/* The master keeps transmitting throughout - every loss below is the
	 * dongle's, not the air's. */
	n = fake_radio_build_ant_frame(frame, TEST_DEVNUM_BASE, TEST_DEV_TYPE,
				       TEST_TRANS_TYPE, test_payload);
	zassert_equal(cycles + 1u,
		      fake_radio_air_master(base + (radiant_time_t)TEST_WINDOW_US / 2u,
					    TEST_PERIOD_US, cycles + 1u, frame, n));

	/* Channel 0 tracks it, re-posting from done() like radiant_channel.c. */
	log.repost = true;
	log.repost_mask = 1u; /* channel 0 only - channel 31 is the search */
	log.next_open[0] = base;
	post_track(0u, base, base + (radiant_time_t)TEST_WINDOW_US);

	/* Channel 31 searches: a standing continuous request, one dwell per
	 * chunk, exactly as api_pump_locked() posts it. */
	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH),
		    search_filter, 8u, base, RADIANT_TIME_NEVER);
	r.chunk_us = 260000u; /* RADIANT_SEARCH_DWELL_DEFAULT_US */
	zassert_ok(radiant_sched_request_rx(31u, &r));

	zassert_ok(radiant_sched_tick());
	fake_radio_advance_to(base + (radiant_time_t)cycles * TEST_PERIOD_US +
			      TEST_PERIOD_US / 2u);

	zassert_true(radiant_sched_pending(31u));
	zassert_equal(0u, log.missed_count[0],
		      "missed %u of %u, served %u", log.missed_count[0], cycles, log.ok_count[0]);
	zassert_true(log.ok_count[0] >= cycles, "served %u of %u", log.ok_count[0], cycles);

	assert_every_window_bounded();
	finish();
}

/*
 * THE GAP A TRUNCATED SCAN CHUNK LEAVES IN FRONT OF A TRACKED WINDOW MUST
 * COVER THE CHUNK'S OWN TAIL, not just the arm lead.
 *
 * This is the test the one above should have been. It passed throughout, on
 * hardware, while the dongle lost exactly every other packet - because
 * fake_radio.c ends an operation at its t_close, and real silicon does not.
 * radiant_radio_hal.h defines t_close as the latest acceptable t_SYNC, and
 * t_sync is the end of the address, so a frame arriving at the last legal
 * instant still has its body and CRC to deliver: the receiver is on for
 * radiant_frame_tail_us() longer than the scheduler's arithmetic assumed.
 *
 * Measured on an nRF54L15 DK, one tracked channel plus a background-scanning
 * channel (the extended-assign byte Zwift sends, which is what makes the sweep
 * run chunks back to back): the chunk's terminal landed 149 us past its
 * t_close - 112 us of search-format tail plus the DISABLED->ISR path - against
 * a min_arm_lead_us of exactly 149. The tracked window was then armed with
 * 23 us of its 254 us span left and heard nothing, and the following window,
 * which only the short remainder chunk preceded, was fine. 50.0 % loss in a
 * perfect OK/FAIL alternation, matching both Zwift captures.
 *
 * So this asserts the SCHEDULE rather than the outcome. A mock that ends
 * operations punctually cannot show the outcome, which is the whole reason the
 * defect survived two tests and a bench session.
 */
ZTEST(radiant_sched, test_a_truncated_scan_leaves_room_for_the_chunks_own_tail)
{
	struct radiant_sched_rx r;
	radiant_time_t          base;
	const struct radiant_pkt_format *scan_fmt =
		radiant_frame_format(RADIANT_FRAME_CFG_SEARCH);
	radiant_time_t          need;
	uint32_t                i;
	uint32_t                checked = 0u;

	bring_up();

	/*
	 * A backend that holds the receiver past t_close by more than the frame
	 * - the CC26x2's rx_start() ends its window at t_close + BYTE_US +
	 * RX_END_SLOP_US, 508 us, because its end trigger stops sync SEARCH
	 * rather than reception. The CC26x2 preset here, so this test covers
	 * caps.rx_close_hold_us as well as the airtime tail; the nRF preset
	 * leaves it zero, so without this line half the arithmetic is
	 * unexercised. One search filter: the preset has two sync words, and
	 * consecutive devnum_lo values are too close to share a window.
	 */
	fake_radio_caps_preset_cc26xx(false);
	zassert_equal(508u, radiant_radio_caps_get()->rx_close_hold_us);

	need = (radiant_time_t)radiant_radio_caps_get()->min_arm_lead_us +
	       RADIANT_SCHED_DISPATCH_SLACK_US +
	       (radiant_time_t)radiant_frame_tail_us(scan_fmt) +
	       (radiant_time_t)radiant_radio_caps_get()->rx_close_hold_us;
	zassert_true(radiant_frame_tail_us(scan_fmt) > 0u);

	base = radiant_radio_now() + 100000u;

	log.repost = true;
	log.repost_mask = 1u;
	log.next_open[0] = base;
	post_track(0u, base, base + (radiant_time_t)TEST_WINDOW_US);

	rx_req_init(&r, scan_fmt, search_filter, 1u, base, RADIANT_TIME_NEVER);
	r.chunk_us = 260000u; /* RADIANT_SEARCH_DWELL_DEFAULT_US */
	zassert_ok(radiant_sched_request_rx(31u, &r));

	zassert_ok(radiant_sched_tick());
	fake_radio_advance_to(base + 20u * (radiant_time_t)TEST_PERIOD_US);

	/*
	 * Every scan chunk immediately followed by a tracked window is one the
	 * scheduler truncated to fit; those are the ones the gap rule is about.
	 * A chunk followed by another chunk was not truncated against anything.
	 */
	for (i = 0u; i + 1u < log.n_armed; i++) {
		radiant_time_t gap;

		if (log.armed[i].ch != 31u || log.armed[i + 1u].ch != 0u) {
			continue;
		}
		zassert_true(log.armed[i + 1u].t_open >= log.armed[i].t_close, "chunk %u", i);
		gap = log.armed[i + 1u].t_open - log.armed[i].t_close;
		zassert_true(gap >= need,
			     "chunk %u gap %u need %u", i, (uint32_t)gap, (uint32_t)need);
		checked++;
	}
	zassert_true(checked > 0u, "%u arms", log.n_armed);

	assert_every_window_bounded();
	finish();
}

/*
 * Cancelling a continuous request stops it, and stops it completely: the radio
 * is idle immediately rather than at the end of the current chunk, and nothing
 * re-arms it afterwards.
 */
ZTEST(radiant_sched, test_cancelling_a_scan_leaves_the_radio_idle)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;

	bring_up();
	t0 = radiant_radio_now();

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), search_filter,
		    4u, t0, RADIANT_TIME_NEVER);
	zassert_ok(radiant_sched_request_rx(9u, &r));
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());
	zassert_false(fake_radio_is_idle());

	zassert_ok(radiant_sched_cancel(9u));
	zassert_true(fake_radio_is_idle(), "%s", fake_radio_busy_reason());
	zassert_false(radiant_sched_pending(9u));
	zassert_equal(0u, log.n_done);

	/* Nothing brings it back. */
	fake_radio_advance(1000000u);
	zassert_equal(1u, fake_radio_arm_count());

	assert_every_window_bounded();
	finish();
}

/* ---------------------------------------------------------------------------
 * Flags and failure modes
 * ---------------------------------------------------------------------------
 */

/* RADIANT_RX_STOP_ON_FIRST survives an unmerged window and is dropped from a merged
 * one. The HAL forbids it on multi-filter windows (more than one master may
 * transmit), so a scheduler that passed it through would get RADIANT_RADIO_EINVAL,
 * which finish() also catches. The other half matters too: it must still be
 * set with nothing to merge, or the receive-current saving is lost. */
ZTEST(radiant_sched, test_stop_on_first_survives_only_an_unmerged_window)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;
	radiant_time_t          open;

	bring_up();
	t0 = radiant_radio_now();
	open = t0 + 100000u;

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING), &track_filter[0],
		    1u, open, open + 50000u);
	r.stop_on_first = true;
	zassert_ok(radiant_sched_request_rx(0u, &r));
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count());
	zassert_true((fake_radio_arm(0u)->flags & RADIANT_RX_STOP_ON_FIRST) != 0u);

	/* The first good frame ends the window: no separate timeout event. */
	air_frame_for(0u, open + 500u);
	fake_radio_advance_to(open + 1000u);
	zassert_equal(1u, log.n_rx);
	zassert_equal(1u, log.ok_count[0]);
	zassert_true(fake_radio_is_idle(), "%s", fake_radio_busy_reason());

	/* Two channels, both asking for it, must not get it. */
	open = radiant_radio_now() + 100000u;
	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING), &track_filter[0],
		    1u, open, open + TEST_WINDOW_US);
	r.stop_on_first = true;
	zassert_ok(radiant_sched_request_rx(0u, &r));
	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING), &track_filter[1],
		    1u, open, open + TEST_WINDOW_US);
	r.stop_on_first = true;
	zassert_ok(radiant_sched_request_rx(1u, &r));
	zassert_ok(radiant_sched_tick());

	zassert_equal(2u, fake_radio_arm_count());
	zassert_equal(2u, fake_radio_arm(1u)->n_filters);
	zassert_equal(0u, fake_radio_arm(1u)->flags & RADIANT_RX_STOP_ON_FIRST);

	fake_radio_advance_past_close(open + TEST_WINDOW_US);
	assert_every_window_bounded();
	finish();
}

/* RADIANT_RADIO_EBUSY leaves the request pending. An arm from thread context can
 * race the callback consuming the operation slot; the backend resolves it
 * with EBUSY, and the core must neither lose the request nor spin on it -
 * the next commit tries again. */
ZTEST(radiant_sched, test_ebusy_leaves_the_request_for_the_next_commit)
{
	radiant_time_t t0;
	radiant_time_t open;

	bring_up();
	t0 = radiant_radio_now();
	open = t0 + 100000u;

	fake_radio_force_next_arm(RADIANT_RADIO_EBUSY);
	post_track(0u, open, open + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(0u, fake_radio_arm(0u)->op);
	zassert_equal(1u, radiant_sched_stats_get()->arm_ebusy);
	zassert_true(radiant_sched_pending(0u));
	zassert_equal(0u, log.n_done);

	zassert_ok(radiant_sched_tick());
	zassert_equal(2u, fake_radio_arm_count());
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(1u)->rc);

	fake_radio_advance_past_close(open + TEST_WINDOW_US);
	zassert_equal(1u, log.ok_count[0]);

	assert_every_window_bounded();
	finish();
}

/* finish(), for a test that forced a refusal on purpose: the same end state,
 * with the forced refusals accounted rather than forbidden (count_rc() counts
 * forced refusals too). Review 2026-10-31, E1-2. */
static void finish_forced(uint32_t etime, uint32_t estate)
{
	const struct fake_radio_stats *st = fake_radio_stats();
	uint8_t ch;

	log.repost = false;
	log.repost_mask = 0u;
	for (ch = 0u; ch < (uint8_t)RADIANT_SCHED_MAX_CHANNELS; ch++) {
		zassert_ok(radiant_sched_cancel(ch));
	}
	zassert_true(fake_radio_is_idle(), "%s", fake_radio_busy_reason());
	zassert_equal(0u, fake_radio_viol_count(), NULL);
	zassert_equal(etime, st->rc_etime, NULL);
	zassert_equal(estate, st->rc_estate, NULL);
	zassert_equal(0u, st->rc_einval, NULL);
	zassert_equal(0u, st->rc_enotsup, NULL);
}

/* ETIME describes the request (the backend is stricter than advertised): it
 * is MISSED and the SAME pass goes on to arm the next channel - stopping
 * would leave the radio idle until the next tick with work pending. */
ZTEST(radiant_sched, test_an_etime_refusal_is_missed_and_the_pass_moves_on)
{
	radiant_time_t open;

	bring_up();
	open = radiant_radio_now() + 100000u;
	post_track(0u, open, open + TEST_WINDOW_US);
	post_track(1u, open + 20000u, open + 20000u + TEST_WINDOW_US);
	fake_radio_force_next_arm(RADIANT_RADIO_ETIME);
	zassert_ok(radiant_sched_tick());

	zassert_equal(2u, fake_radio_arm_count());
	zassert_equal(RADIANT_RADIO_ETIME, fake_radio_arm(0u)->rc);
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(1u)->rc);
	zassert_equal(1u, log.missed_count[0]);
	zassert_false(radiant_sched_pending(0u));
	zassert_equal(1u, radiant_sched_stats_get()->arm_rejected);

	fake_radio_advance_past_close(open + 20000u + TEST_WINDOW_US);
	zassert_equal(1u, log.ok_count[1]);
	finish_forced(1u, 0u);
}

/*
 * An ETIME refusal costs time: the nRF backend refuses after writing its start
 * compare too late, so the clock has moved on by the time the pass hears it.
 * The retry must plan from that later instant. Planning it from the pass's
 * first `now` hands the backend an arm that is already inside its lead, which
 * is refused too: the cascade seen on the bench (archive/benchmarks/
 * 2026-11-16-b4-pair/README.md, three refusals in one pass).
 *
 * Two windows on different RF channels, so they cannot merge. The first is
 * refused with the clock advanced by just under the arm lead. The second opens
 * after the first pass's earliest instant but before the refusal's
 * now + lead: still armable for its rest, from the later instant.
 */
ZTEST(radiant_sched, test_an_etime_retry_plans_from_the_time_after_the_refusal)
{
	struct radiant_sched_rx r;
	const struct fake_radio_arm *a;
	radiant_time_t t0;
	radiant_time_t lead;

	bring_up();
	lead = (radiant_time_t)radiant_radio_caps_get()->min_arm_lead_us;
	zassert_true(lead > 20u, "the preset's lead is %u us", (unsigned)lead);
	t0 = radiant_radio_now();
	post_track(0u, t0 + lead + 10u, t0 + lead + 10u + TEST_WINDOW_US);
	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING),
		    &track_filter[1], 1u, t0 + lead + 100u,
		    t0 + lead + 100u + TEST_WINDOW_US);
	r.rf_index = 26u;
	zassert_ok(radiant_sched_request_rx(1u, &r));
	fake_radio_force_next_arm(RADIANT_RADIO_ETIME);
	fake_radio_set_forced_arm_cost_us((uint32_t)lead - 10u);
	zassert_ok(radiant_sched_tick());

	/* One refusal, the forced one: the retry was not refused as well. */
	zassert_equal(1u, radiant_sched_stats_get()->arm_rejected, "%u refusals",
		      radiant_sched_stats_get()->arm_rejected);
	zassert_equal(2u, fake_radio_arm_count(), "%u arm calls",
		      fake_radio_arm_count());
	zassert_equal(RADIANT_RADIO_ETIME, fake_radio_arm(0u)->rc);
	a = fake_radio_arm(1u);
	zassert_not_null(a);
	zassert_equal(RADIANT_RADIO_OK_RC, a->rc, "the retry was refused rc %d", a->rc);
	zassert_equal(26u, a->rf_index);
	/* The retry respected the backend's lead from the instant it was made. */
	zassert_true(a->t_open >= a->t_arm + lead,
		     "retry opens %d us after its arm call, lead %u",
		     (int)((int64_t)a->t_open - (int64_t)a->t_arm), (unsigned)lead);
	zassert_equal(1u, log.missed_count[0]);
	zassert_equal(0u, log.missed_count[1]);

	fake_radio_advance_past_close(t0 + lead + 100u + TEST_WINDOW_US);
	zassert_equal(1u, log.ok_count[1]);
	finish_forced(1u, 0u);
}

/*
 * A refusal that is not ETIME costs time too (an arbiter answering EDENIED
 * after a while), but the pass keeps its first `now`, so the next channel's arm
 * lands inside min_arm_lead_us by that cost. The real backends refuse only
 * inside their hardware floor (backend drift item 7): between the floor and
 * the lead the arm succeeds, so the window is kept, not taken as DONE_MISSED
 * with a fresh now. Two windows on different RF channels, so they cannot
 * merge; the first arm is the refused one.
 */
static void band_arm_case(uint32_t cost_us, uint8_t *served_out,
			  radiant_time_t *open_out)
{
	const struct fake_radio_arm *a;
	struct radiant_sched_rx r;
	radiant_time_t open;
	radiant_time_t lead;
	uint8_t served;

	bring_up();
	lead = (radiant_time_t)radiant_radio_caps_get()->min_arm_lead_us;
	open = radiant_radio_now() + lead + 10u;
	post_track(0u, open, open + TEST_WINDOW_US);
	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING),
		    &track_filter[1], 1u, open, open + TEST_WINDOW_US);
	r.rf_index = 26u;
	zassert_ok(radiant_sched_request_rx(1u, &r));
	fake_radio_force_next_arm(RADIANT_RADIO_EDENIED);
	fake_radio_set_forced_arm_cost_us(cost_us);
	fake_radio_allow_inside_lead(true);
	zassert_ok(radiant_sched_tick());

	zassert_equal(2u, fake_radio_arm_count(), "%u arm calls",
		      fake_radio_arm_count());
	zassert_equal(RADIANT_RADIO_EDENIED, fake_radio_arm(0u)->rc);
	a = fake_radio_arm(1u);
	zassert_equal(RADIANT_RADIO_OK_RC, a->rc, "the band arm was refused rc %d",
		      a->rc);
	zassert_true(a->inside_lead, "opens %d us after its arm call, lead %u",
		     (int)((int64_t)a->t_open - (int64_t)a->t_arm),
		     (unsigned)lead);
	zassert_equal(open, a->t_open, "the core moved the window");
	zassert_equal(1u, fake_radio_stats()->arms_inside_lead);
	zassert_equal(0u, fake_radio_stats()->rc_etime);
	served = (a->rf_index == 26u) ? 1u : 0u;
	zassert_equal(0u, log.missed_count[served]);
	*served_out = served;
	*open_out = open;
}

ZTEST(radiant_sched, test_an_arm_pushed_inside_the_lead_keeps_its_window)
{
	uint8_t served;
	radiant_time_t open;

	band_arm_case(60u, &served, &open);
	fake_radio_advance_past_close(open + TEST_WINDOW_US);
	zassert_equal(1u, log.ok_count[served]);
	zassert_equal(0u, log.missed_count[served]);
	finish_forced(0u, 0u);
}

/* The same on the CC26x2, whose window is kept but starts late (the
 * backend's pastTrig start; test_fake_radio.c shows the head it loses). */
ZTEST(radiant_sched, test_a_cc26xx_arm_inside_the_lead_keeps_a_late_window)
{
	uint8_t served;
	radiant_time_t open;
	const struct fake_radio_arm *a;

	fake_radio_caps_preset_cc26xx(false);
	/* 100 us: the retune's 400 us floor still fits inside 600 - 90. */
	band_arm_case(100u, &served, &open);
	a = fake_radio_arm(1u);
	/* Its command starts 150 + 48 us ahead of t_open and cannot start
	 * before the retune floor (400 us after the arm), so it is late. */
	zassert_true(a->t_arm + 400u + 150u + 48u > open, "no head to lose");
	fake_radio_advance_past_close(open + TEST_WINDOW_US);
	zassert_equal(1u, log.ok_count[served]);
	finish_forced(0u, 0u);
}

/* ESTATE describes the radio (disabled), not the request: nothing consumed,
 * nothing reported, the next commit arms it. */
ZTEST(radiant_sched, test_an_estate_refusal_keeps_the_request)
{
	radiant_time_t open;

	bring_up();
	open = radiant_radio_now() + 100000u;
	fake_radio_force_next_arm(RADIANT_RADIO_ESTATE);
	post_track(0u, open, open + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(0u, log.n_done);
	zassert_true(radiant_sched_pending(0u));

	zassert_ok(radiant_sched_tick());
	zassert_equal(2u, fake_radio_arm_count());
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(1u)->rc);
	fake_radio_advance_past_close(open + TEST_WINDOW_US);
	zassert_equal(1u, log.ok_count[0]);
	finish_forced(0u, 1u);
}

/* Rule 4: merging may widen the leader's window to
 * RADIANT_SCHED_MERGE_SPAN_MAX_US and no further, however long a member's own
 * window is - a merged window must not outlive the 2.19 ms master-to-slave
 * turnaround. Every other merge test's union is under 2 ms, so the cap never
 * bound in any of them (review 2026-10-31, E1-3). The member's middle, where its
 * frame is due, is inside the cap and its end is not. */
ZTEST(radiant_sched, test_a_merged_union_is_capped_at_the_merge_span)
{
	radiant_time_t open;
	const struct fake_radio_arm *a;

	bring_up();
	open = radiant_radio_now() + 100000u;
	post_track(0u, open, open + 400u);
	post_track(1u, open + 300u, open + 3000u);
	zassert_ok(radiant_sched_tick());

	a = fake_radio_arm(0u);
	zassert_not_null(a);
	zassert_equal(2u, a->n_filters);
	zassert_equal(open, a->t_open);
	zassert_equal(open + RADIANT_SCHED_MERGE_SPAN_MAX_US, a->t_close,
		      "%u us", (unsigned)(a->t_close - a->t_open));

	fake_radio_advance_past_close(a->t_close);
	assert_every_window_bounded();
	finish();
}

/* The one production feed of the noise histogram: an empty tracked window's
 * terminal, attributed to the rf_index it was armed on (end_armed() clears
 * armed_rf, so a reordering attributes to rf 0). test_noise.c registers its
 * own callbacks and never reached this (review 2026-10-31, E1-4). */
ZTEST(radiant_sched, test_an_empty_window_feeds_the_noise_floor_on_its_own_rf)
{
	struct radiant_noise_report r;
	radiant_time_t              open;
	uint32_t                    i;

	radiant_noise_reset();
	bring_up();
	fake_radio_set_noise(-92);
	open = radiant_radio_now() + 100000u;
	for (i = 0u; i < RADIANT_NOISE_MIN_SAMPLES; i++) {
		post_track(0u, open, open + TEST_WINDOW_US);
		zassert_ok(radiant_sched_tick());
		fake_radio_advance_past_close(open + TEST_WINDOW_US);
		open += TEST_PERIOD_US;
	}
	zassert_true(radiant_noise_get(0u, &r));
	zassert_equal(RADIANT_RF_INDEX_ANT_PLUS, r.rf_index, "rf %u", (unsigned)r.rf_index);
	zassert_equal(RADIANT_NOISE_MIN_SAMPLES, r.samples, NULL);
	zassert_equal(-92, r.floor_dbm, NULL);
	finish();
}

/* A CRC failure must not end a STOP_ON_FIRST window: the frame that follows a
 * collision in the same window is the one the window exists for (review
 * 2026-10-31, E1-8). */
ZTEST(radiant_sched, test_a_crc_failure_does_not_end_a_stop_on_first_window)
{
	struct radiant_sched_rx r;
	struct fake_radio_air   air;
	uint8_t                 frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t                 n;
	radiant_time_t          open;

	bring_up();
	open = radiant_radio_now() + 100000u;
	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING),
		    &track_filter[0], 1u, open, open + TEST_WINDOW_US);
	r.stop_on_first = true;
	r.report_crc_fail = true;
	zassert_ok(radiant_sched_request_rx(0u, &r));
	zassert_ok(radiant_sched_tick());

	n = fake_radio_build_ant_frame(frame, (uint16_t)TEST_DEVNUM_BASE,
				       TEST_DEV_TYPE, TEST_TRANS_TYPE, test_payload);
	fake_radio_air_init(&air);
	air.t_sync = open + 100u;
	memcpy(air.bytes, frame, n);
	air.len = n;
	air.crc_bad = true;
	zassert_ok(fake_radio_air_add(&air));
	air_frame_for(0u, open + 300u);

	fake_radio_advance_past_close(open + TEST_WINDOW_US);
	zassert_equal(2u, log.n_rx);
	zassert_equal(RADIANT_RADIO_STATUS_CRC_FAIL, log.rx[0].status);
	zassert_equal(RADIANT_RADIO_STATUS_OK, log.rx[1].status);
	finish();
}

/* An armed operation whose terminal never comes (the backend lost it - a
 * compare written behind the counter, say) is reclaimed once it is
 * RADIANT_SCHED_ARMED_STALE_US past its own end. want_preempt() never displaces
 * an already-open window, so without this every later request waits forever
 * (review 2026-10-31, A9-3). The assertion is on the SCHEDULE: the mock can
 * withhold a terminal, it cannot write a compare in the past. */
ZTEST(radiant_sched, test_an_operation_that_never_terminates_is_reclaimed)
{
	radiant_time_t t0;
	const struct fake_radio_arm *last;

	bring_up();
	fake_radio_set_rx_terminal_delay_us(1000000u);
	t0 = radiant_radio_now();
	post_track(0u, t0 + 10000u, t0 + 10200u);
	zassert_ok(radiant_sched_tick());

	/* Not yet: a terminal this late is still not declared lost. */
	fake_radio_advance_to(t0 + 10200u + RADIANT_SCHED_ARMED_STALE_US - 1000u);
	zassert_ok(radiant_sched_tick());
	zassert_equal(0u, radiant_sched_stats_get()->armed_stale);
	zassert_equal(0u, log.aborted_count[0]);

	fake_radio_advance_to(t0 + 10200u + 150000u);
	post_track(1u, t0 + 400000u, t0 + 400200u);
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, radiant_sched_stats_get()->armed_stale);
	zassert_equal(1u, log.aborted_count[0]);
	last = fake_radio_last_arm();
	zassert_not_null(last, NULL);
	zassert_equal(t0 + 400000u, last->t_open);

	fake_radio_restore_delays();
	fake_radio_advance_to(t0 + 400200u + 1100000u);
	finish();
}

/*
 * radiant_sched_recheck_at(), which the ANT API's event thread sleeps on
 * (battery plan, Stream A): NEVER with nothing pending; 0 while a refused
 * request waits with nothing armed, which only a tick retries; with an
 * operation armed, the instant just past the stale bound the reclaim above
 * tests, since the terminal runs the next pass before that.
 */
ZTEST(radiant_sched, test_recheck_at_says_when_only_a_tick_can_help)
{
	radiant_time_t               t0;
	const struct fake_radio_arm *a;

	bring_up();
	zassert_equal(RADIANT_TIME_NEVER, radiant_sched_recheck_at(),
		      "nothing pending, and a pass is still wanted");

	t0 = radiant_radio_now();
	fake_radio_force_next_arm(RADIANT_RADIO_EBUSY);
	post_track(0u, t0 + 10000u, t0 + 10200u);
	zassert_ok(radiant_sched_tick());
	zassert_true(radiant_sched_pending(0u), "setup: the refused request was dropped");
	zassert_equal(0u, radiant_sched_recheck_at(),
		      "a request refused EBUSY waits for a tick, unannounced");

	zassert_ok(radiant_sched_tick());
	a = fake_radio_last_arm();
	zassert_not_null(a, NULL);
	zassert_false(a->terminated, "setup: the retry did not arm");
	zassert_equal(a->t_close + RADIANT_SCHED_ARMED_STALE_US + 1u,
		      radiant_sched_recheck_at(),
		      "an armed window's recheck is not its stale bound");

	fake_radio_advance_past_close(t0 + 10200u);
	zassert_equal(RADIANT_TIME_NEVER, radiant_sched_recheck_at(),
		      "a completed window left a recheck behind");
	finish();
}

/* A backend reporting it could not complete an operation ends the request
 * rather than leaving it in flight forever - a scheduler with no case for
 * RADIANT_RADIO_STATUS_FAILED would hold the channel in flight and never
 * schedule it again. */
ZTEST(radiant_sched, test_a_failed_operation_ends_the_request)
{
	radiant_time_t t0;
	radiant_time_t open;

	bring_up();
	t0 = radiant_radio_now();
	open = t0 + 100000u;

	post_track(0u, open, open + TEST_WINDOW_US);
	fake_radio_force_next_terminal(RADIANT_RADIO_STATUS_FAILED);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());

	fake_radio_advance_past_close(open + TEST_WINDOW_US);
	zassert_equal(1u, log.n_done);
	zassert_equal(RADIANT_SCHED_DONE_FAILED, log.done[0].why);
	zassert_false(radiant_sched_pending(0u));
	zassert_true(fake_radio_is_idle(), "%s", fake_radio_busy_reason());

	assert_every_window_bounded();
	finish();
}

/* ---------------------------------------------------------------------------
 * Denial - an arbitrated backend lending the radio to another stack
 * ---------------------------------------------------------------------------
 */

/* A bounded window the backend refused at the arm call is consumed and
 * reported as DENIED, never MISSED (which a channel counts eight of before
 * deciding its sensor is gone) or FAILED (request-is-broken). A denial is a
 * statement about the other stack, the owner's business - and the request
 * must not be left in the table, or it retries forever. */
ZTEST(radiant_sched, test_a_denied_arm_is_reported_as_denied_and_consumed)
{
	radiant_time_t t0;
	radiant_time_t open;

	bring_up();
	t0 = radiant_radio_now();
	open = t0 + 100000u;

	fake_radio_force_next_arm(RADIANT_RADIO_EDENIED);
	post_track(0u, open, open + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(0u, fake_radio_arm(0u)->op);
	zassert_equal(1u, radiant_sched_stats_get()->arm_denied);
	zassert_equal(1u, radiant_sched_stats_get()->denied);
	zassert_equal(0u, radiant_sched_stats_get()->missed);
	zassert_equal(0u, radiant_sched_stats_get()->arm_rejected);
	zassert_equal(1u, log.n_done);
	zassert_equal(RADIANT_SCHED_DONE_DENIED, log.done[0].why);
	zassert_false(radiant_sched_pending(0u));

	assert_every_window_bounded();
	finish();
}

/* test_event.c's radiant_event_wakeup() counter. */
uint32_t test_event_wakeups(void);

/* 120 Hz: the gear changer's slot, the shortest period in use. */
#define FAST_PERIOD_US 8331u

/*
 * An arbiter that cannot take a request right now (the MPSL gate with both of
 * its requests still unanswered) refuses at the arm call, whatever instant is
 * asked for. The owner answers a refusal with its next slot, from the done
 * callback, so offering that one at once was refused as well, and so on to the
 * pass's step limit: one busy moment cost a 120 Hz master its next 75 slots,
 * 0.6 s of silence (bench, 2026-12-15). One refusal may cost one slot. The next
 * one is held and tried again a little later.
 */
ZTEST(radiant_sched, test_a_busy_arbiter_costs_a_fast_channel_slots_not_seconds)
{
	const uint32_t refusals = 12u;
	radiant_time_t base;
	radiant_time_t last;
	uint32_t       wakes;

	bring_up();
	base = radiant_radio_now() + 20000u;
	log.repost = true;
	log.repost_period_us = FAST_PERIOD_US;
	log.next_open[0] = base;

	wakes = test_event_wakeups();
	fake_radio_force_arm_repeat(RADIANT_RADIO_EDENIED, refusals);
	post_track(0u, base, base + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, log.denied_count[0], "%u slots given up in one pass",
		      log.denied_count[0]);
	zassert_equal(base + FAST_PERIOD_US, log.next_open[0]);
	zassert_true(radiant_sched_pending(0u), "the next slot was not held");
	zassert_equal(1u, test_event_wakeups() - wakes,
		      "the owner's thread was not told to come back");

	/* The owner's thread, which sleeps on recheck_at(). */
	for (uint32_t i = 2u; i < refusals; i++) {
		radiant_time_t at = radiant_sched_recheck_at();

		zassert_true(at > radiant_radio_now(),
			     "held, but the owner is left on its slow tick");
		zassert_true(at <= radiant_radio_now() + 2000u, "retry too late");
		fake_radio_advance_to(at);
		zassert_ok(radiant_sched_tick());
	}
	zassert_equal(1u, test_event_wakeups() - wakes,
		      "a retry rang the thread that made it: a spin");
	last = radiant_radio_now();
	zassert_equal(base + FAST_PERIOD_US, log.next_open[0],
		      "%u more slots given up while the arbiter was busy",
		      (uint32_t)((log.next_open[0] - base) / FAST_PERIOD_US) - 1u);

	/* The arbiter has room again: the slot being held goes out. */
	fake_radio_advance_to(radiant_sched_recheck_at());
	zassert_ok(radiant_sched_tick());
	fake_radio_advance_to(last + 4u * FAST_PERIOD_US);
	zassert_true(log.ok_count[0] >= 1u, "nothing was armed afterwards");
	zassert_equal(0u, log.missed_count[0], NULL);

	log.repost = false;
	fake_radio_advance_to(last + 8u * FAST_PERIOD_US);
	assert_every_window_bounded();
	finish();
}

/* A held slot that runs out of time was still refused by the arbiter: DENIED,
 * never MISSED, which a channel counts towards losing its sensor. */
ZTEST(radiant_sched, test_a_held_slot_that_expires_is_denied_not_missed)
{
	radiant_time_t base;

	bring_up();
	base = radiant_radio_now() + 20000u;
	log.repost = true;
	log.repost_period_us = FAST_PERIOD_US;
	log.next_open[0] = base;

	fake_radio_force_arm_repeat(RADIANT_RADIO_EDENIED, 1000u);
	post_track(0u, base, base + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	while (radiant_radio_now() < base + 10u * FAST_PERIOD_US) {
		fake_radio_advance_to(radiant_sched_recheck_at());
		zassert_ok(radiant_sched_tick());
	}
	zassert_equal(0u, log.missed_count[0], "%u refused slots reported MISSED",
		      log.missed_count[0]);
	/* One slot each, as time passes: no faster and no slower. */
	zassert_within(log.denied_count[0], 11u, 1u, "%u slots in ten periods",
		       log.denied_count[0]);

	log.repost = false;
	fake_radio_force_arm_repeat(RADIANT_RADIO_OK_RC, 0u);
	fake_radio_advance_to(radiant_sched_recheck_at());
	zassert_ok(radiant_sched_tick());
	fake_radio_advance_to(radiant_radio_now() + 4u * FAST_PERIOD_US);
	assert_every_window_bounded();
	finish();
}

/*
 * Two channels beside a busy arbiter (a gear changer: its own beacon and the
 * one stock displays read). Channel 0's slot is held; the pass that held it
 * ended there, so channel 1's request is neither held nor booked, and
 * radiant_sched_recheck_at() answers 0 for it: the owner's 50 ms tick, six of
 * channel 0's slots. CONFIG_RADIANT_SCHED_HELD_RETRY_ALWAYS keeps the retry.
 */
static radiant_time_t held_beside_waiting(void)
{
	radiant_time_t base;

	bring_up();
	base = radiant_radio_now() + 20000u;
	log.repost = true;
	log.repost_mask = 1u;
	log.repost_period_us = FAST_PERIOD_US;
	log.next_open[0] = base;
	fake_radio_force_arm_repeat(RADIANT_RADIO_EDENIED, UINT32_MAX);
	post_track(0u, base, base + TEST_WINDOW_US);
	/* clear of channel 0's windows, and after its second */
	post_track(1u, base + FAST_PERIOD_US + 4000u,
		   base + FAST_PERIOD_US + 4000u + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, radiant_sched_stats_get()->arm_held, "setup: nothing held");
	zassert_true(radiant_sched_pending(1u), "setup: channel 1 is not waiting");
	zassert_equal(0u, log.denied_count[1], "setup: channel 1 was tried");
	return base;
}

#if defined(CONFIG_RADIANT_SCHED_HELD_RETRY_ALWAYS)
ZTEST(radiant_sched, test_a_held_retry_outlives_a_waiting_request)
{
	radiant_time_t base = held_beside_waiting();
	radiant_time_t t0 = radiant_radio_now();
	uint32_t       passes = 0u;

	while (radiant_radio_now() < t0 + 10000u) {
		radiant_time_t at = radiant_sched_recheck_at();

		zassert_true(at > radiant_radio_now() &&
				     at <= radiant_radio_now() + RADIANT_SCHED_HELD_RETRY_US,
			     "the held retry was not kept: %llu at %llu",
			     (unsigned long long)at,
			     (unsigned long long)radiant_radio_now());
		fake_radio_advance_to(at);
		zassert_ok(radiant_sched_tick());
		passes++;
	}
	zassert_equal(10u, passes, "%u passes in 10 ms of refusals", passes);

	/* The arbiter has room again: both go out, in time. */
	fake_radio_force_arm_repeat(RADIANT_RADIO_OK_RC, 0u);
	fake_radio_advance_to(radiant_sched_recheck_at());
	zassert_ok(radiant_sched_tick());
	fake_radio_advance_to(base + 3u * FAST_PERIOD_US);
	zassert_equal(1u, log.ok_count[1], "channel 1's slot was lost");
	zassert_true(log.ok_count[0] >= 1u, "channel 0's slot was lost");
	zassert_equal(0u, log.missed_count[0] + log.missed_count[1], NULL);
	log.repost = false;
	fake_radio_advance_to(radiant_radio_now() + 2u * FAST_PERIOD_US);
	assert_every_window_bounded();
	finish();
}

/* A pass that stops at another channel's request (EBUSY) never tries the held
 * one, so its instant is not moved on and passes. The next is a whole interval
 * away all the same: an instant in the past would be a pass every microsecond. */
ZTEST(radiant_sched, test_a_held_retry_never_tried_does_not_spin)
{
	radiant_time_t base = held_beside_waiting();
	radiant_time_t t0;
	uint32_t       passes = 0u;

	/* Channel 1 comes first now, and the backend cannot take it. */
	post_track(1u, base + 4000u, base + 4000u + TEST_WINDOW_US);
	fake_radio_force_arm_repeat(RADIANT_RADIO_EBUSY, UINT32_MAX);
	t0 = radiant_radio_now();
	while (radiant_radio_now() < t0 + 10000u) {
		fake_radio_advance_to(radiant_sched_recheck_at());
		zassert_ok(radiant_sched_tick());
		passes++;
		zassert_true(passes <= 10u, "a pass every %llu us",
			     (unsigned long long)((radiant_radio_now() - t0) / passes));
	}
	zassert_equal(10u, passes, "the held retry was given up: %u passes", passes);

	log.repost = false;
	fake_radio_force_arm_repeat(RADIANT_RADIO_OK_RC, 0u);
	zassert_ok(radiant_sched_tick());
	fake_radio_advance_to(base + 4u * FAST_PERIOD_US);
	assert_every_window_bounded();
	finish();
}
#else
ZTEST(radiant_sched, test_a_waiting_request_leaves_a_held_one_to_the_tick)
{
	(void)held_beside_waiting();
	zassert_equal(0u, radiant_sched_recheck_at(), "the default changed");
	log.repost = false;
	fake_radio_force_arm_repeat(RADIANT_RADIO_OK_RC, 0u);
	zassert_ok(radiant_sched_tick());
	fake_radio_advance_to(radiant_radio_now() + 60000u);
	assert_every_window_bounded();
	finish();
}
#endif

/* The same fact arriving late: accepted, then never granted. This is the
 * ordinary MPSL shape - the request is placed, the other stack wins the slot,
 * BLOCKED comes back after the window should have opened - and it must reach
 * the owner as DENIED, not ABORTED, since ABORTED means the window HAD opened
 * (which decides whether a scan's dwell is credited). */
ZTEST(radiant_sched, test_a_denied_terminal_is_not_an_abort)
{
	radiant_time_t t0;
	radiant_time_t open;

	bring_up();
	t0 = radiant_radio_now();
	open = t0 + 100000u;

	post_track(0u, open, open + TEST_WINDOW_US);
	fake_radio_force_next_terminal(RADIANT_RADIO_STATUS_DENIED);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());

	fake_radio_advance_past_close(open + TEST_WINDOW_US);
	zassert_equal(1u, log.n_done);
	zassert_equal(RADIANT_SCHED_DONE_DENIED, log.done[0].why);
	zassert_equal(0u, log.aborted_count[0], NULL);
	zassert_equal(1u, radiant_sched_stats_get()->denied);
	zassert_equal(0u, radiant_sched_stats_get()->arm_denied);
	zassert_false(radiant_sched_pending(0u));
	zassert_true(fake_radio_is_idle(), "%s", fake_radio_busy_reason());

	assert_every_window_bounded();
	finish();
}

/* A CONTINUOUS request survives a run of denials, and the pass still
 * terminates - two properties in tension. The request must not be consumed
 * (a denied scan chunk wants the next gap), but retrying it within the same
 * pass would burn the whole iteration budget refusing against the same
 * arbiter. fake_radio's arm log checks the second: one refused arm per
 * commit, not thirty. */
ZTEST(radiant_sched, test_a_denied_scan_chunk_keeps_the_request_and_ends_the_pass)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;
	uint32_t            arms_after_first;

	bring_up();
	t0 = radiant_radio_now();

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), search_filter,
		    8u, t0, RADIANT_TIME_NEVER);
	r.chunk_us = 50000u;
	zassert_ok(radiant_sched_request_rx(31u, &r));

	fake_radio_force_arm_repeat(RADIANT_RADIO_EDENIED, 8u);
	zassert_ok(radiant_sched_tick());

	arms_after_first = fake_radio_arm_count();
	zassert_equal(1u, arms_after_first, "%u arms", arms_after_first);
	zassert_true(radiant_sched_pending(31u));

	/* Several more commits, each costing exactly one refusal. */
	zassert_ok(radiant_sched_tick());
	zassert_ok(radiant_sched_tick());
	zassert_equal(3u, fake_radio_arm_count(), NULL);
	zassert_equal(3u, radiant_sched_stats_get()->arm_denied);
	zassert_true(radiant_sched_pending(31u), NULL);

	/* And when the air comes back the scan simply resumes - no re-post, no
	 * pump, no thread. */
	fake_radio_force_arm_repeat(RADIANT_RADIO_OK_RC, 0u);
	zassert_ok(radiant_sched_tick());
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_arm(fake_radio_arm_count() - 1u)->rc);

	fake_radio_advance(200000u);
	zassert_true(fake_radio_arm_count() > 5u);

	assert_every_window_bounded();
	finish();
}

/*
 * A CONTINUOUS request survives the RADIO reporting ABORTED, not just a
 * preemption - the twin of the denial test above, and the case that actually
 * shipped broken.
 *
 * Two ways a scan chunk stops early went through different code: abort_armed()
 * (scheduler preempting itself) always kept the request, but end_armed()
 * handling a backend RADIANT_RADIO_STATUS_ABORTED (an MPSL timeslot cutting a chunk
 * short) dropped it - the same event meant "paused" down one path and
 * "finished" down the other. No existing test caught it: preemption tests
 * never reach end_armed(), and every end_armed() test used OK. On the bench
 * it caused a total wedge (0/100 packets beside a BLE advertiser, vs 406/406
 * without) because radiant_api.c keeps its search slot bound across an
 * ABORTED, so with the request deleted underneath it neither layer moves.
 *
 * The assertion is on the REQUEST SURVIVING: the wedge is a lost request, and
 * everything downstream is a consequence.
 */
ZTEST(radiant_sched, test_an_aborted_scan_chunk_keeps_the_standing_request)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;
	uint32_t            arms_before;

	bring_up();
	t0 = radiant_radio_now();

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), search_filter,
		    8u, t0, RADIANT_TIME_NEVER);
	r.chunk_us = 50000u;
	zassert_ok(radiant_sched_request_rx(31u, &r));
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count(), NULL);

	/* The chunk armed and opened, and then the air was taken away - the
	 * backend's ABORTED, not the scheduler's own preemption. */
	arms_before = fake_radio_arm_count();
	fake_radio_force_next_terminal(RADIANT_RADIO_STATUS_ABORTED);
	fake_radio_advance(60000u);

	zassert_true(radiant_sched_pending(31u));

	/* And having survived, it resumes on its own, exactly as it does after a
	 * denial. A request that is kept but never armed again is the same wedge
	 * with a different signature. */
	fake_radio_advance(200000u);
	zassert_true(fake_radio_arm_count() > arms_before);

	assert_every_window_bounded();
	finish();
}

/* ---------------------------------------------------------------------------
 * caps.max_window_us - the arbitrated backend's operation-length ceiling
 * ---------------------------------------------------------------------------
 */

/*
 * A backend that cannot arm a long window gets a short REQUEST, not a long
 * one it has to shorten behind the scheduler's back. The wrong version is
 * plausible and silent: a backend that accepted 250 ms and quietly ran 20 ms
 * would have the sweep credit 250 ms of listening for 20 ms of it, silently
 * breaking "certain within one sweep". fake_radio refuses an over-long window
 * with ENOTSUP, and finish() asserts rc_enotsup == 0, so a regression here
 * fails the whole suite.
 */
ZTEST(radiant_sched, test_a_capped_backend_gets_shorter_chunks_not_shortened_ones)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;
	uint32_t            i;

	bring_up();
	/* The CC26x2 coex preset, whose ceiling is 20 ms; one search filter
	 * for its two sync words (consecutive devnum_lo are too close). */
	fake_radio_caps_preset_cc26xx(true);
	zassert_equal(20000u, radiant_radio_caps_get()->max_window_us);
	t0 = radiant_radio_now();

	/* A chunk five times the ceiling. */
	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), search_filter,
		    1u, t0, RADIANT_TIME_NEVER);
	r.chunk_us = 100000u;
	zassert_ok(radiant_sched_request_rx(31u, &r));
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(0u)->rc);
	zassert_equal(20000u,
		      (uint32_t)(fake_radio_arm(0u)->t_close -
				 fake_radio_arm(0u)->t_open));

	/*
	 * And the dwell is not lost, it is chunked: several windows in a row,
	 * every one of them inside the ceiling. A continuous request is not
	 * consumed by a chunk that ended normally, which is the machinery this
	 * relies on rather than new machinery of its own.
	 */
	fake_radio_advance(250000u);
	zassert_true(fake_radio_arm_count() >= 8u, "%u chunks", fake_radio_arm_count());
	for (i = 0u; i < fake_radio_arm_count(); i++) {
		const struct fake_radio_arm *a = fake_radio_arm(i);

		if (a->kind != FAKE_RADIO_ARM_RX || a->rc != RADIANT_RADIO_OK_RC) {
			continue;
		}
		zassert_true(a->t_close - a->t_open <= 20000u,
			     "arm %u ran %u us", i, (uint32_t)(a->t_close - a->t_open));
	}
	zassert_true(radiant_sched_pending(31u), NULL);

	assert_every_window_bounded();
	finish();
	fake_radio_caps_mut()->max_window_us = 0u;
}

/* Zero means unbounded - the answer every backend that owns the radio gives.
 * Nothing changes for them: "inert unless asked for" is the entire
 * compatibility claim of this field. */
ZTEST(radiant_sched, test_an_uncapped_backend_is_completely_unaffected)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;
	uint16_t            lead;

	bring_up();
	zassert_equal(0u, radiant_radio_caps_get()->max_window_us);
	t0 = radiant_radio_now();
	lead = radiant_radio_caps_get()->min_arm_lead_us;

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), search_filter,
		    8u, t0, RADIANT_TIME_NEVER);
	r.chunk_us = 100000u;
	zassert_ok(radiant_sched_request_rx(31u, &r));
	zassert_ok(radiant_sched_tick());

	zassert_equal(t0 + (radiant_time_t)lead + 100000u,
		      fake_radio_arm(0u)->t_close);

	assert_every_window_bounded();
	finish();
}

/* ---------------------------------------------------------------------------
 * follow_on_us - reserving the reply
 * ---------------------------------------------------------------------------
 */

/* The reserve reaches the backend, and on a merged window it is the MAXIMUM
 * over members, not the leader's - any member sharing the window may be the
 * one whose frame becomes an acknowledged-data reply, so taking the leader's
 * number would under-reserve exactly when merging did its job. */
ZTEST(radiant_sched, test_the_follow_on_reserve_reaches_the_backend)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;
	radiant_time_t          open;

	bring_up();
	t0 = radiant_radio_now();
	open = t0 + 100000u;

	/* Two channels whose windows overlap, so they merge; only the second
	 * asks for a reserve. */
	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING),
		    &track_filter[0], 1u, open, open + TEST_WINDOW_US);
	r.follow_on_us = 0u;
	zassert_ok(radiant_sched_request_rx(0u, &r));

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING),
		    &track_filter[1], 1u, open, open + TEST_WINDOW_US);
	r.follow_on_us = 4150u;
	zassert_ok(radiant_sched_request_rx(1u, &r));

	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(2u, fake_radio_arm(0u)->n_filters, NULL);
	zassert_equal(4150u, fake_radio_arm(0u)->follow_on_us);

	fake_radio_advance_past_close(open + TEST_WINDOW_US);

	assert_every_window_bounded();
	finish();
}

/* An arbitrated backend's two leads: a fresh reservation needs 24 ms of notice
 * (the MPSL gate's PLACE_LEAD_US), arming inside air already held needs only
 * the peripheral's own lead. */
static void arbitrated_leads(void)
{
	fake_radio_caps_mut()->min_arm_lead_us = 24000u;
	fake_radio_caps_mut()->min_arm_lead_in_grant_us = 200u;
}

/* The exchange a slave's queued command makes from inside one grant: the
 * master's frame is heard in a tracked window carrying the full exchange
 * reserve, the command goes out SLOT_REPLY_US later, and its completion opens
 * the acknowledgement window REPLY_US after that. Both follow-ons are far
 * inside a fresh reservation's lead and must still be armed, at their exact
 * instants, from their callbacks - on MPSL this chain was refused at the first
 * link on every exchange (60 of 60 commands failed on the bench). */
ZTEST(radiant_sched, test_follow_ons_inside_the_reserve_use_the_in_grant_lead)
{
	radiant_time_t open;
	radiant_time_t heard_at;
	radiant_time_t tx_at;

	arbitrated_leads();
	bring_up();
	open = radiant_radio_now() + 100000u;
	heard_at = open + 200u;
	tx_at = heard_at + (radiant_time_t)RADIANT_TRANSFER_SLOT_REPLY_US;

	log.follow_on_us[1] = 4150u;
	post_track(1u, open, open + 400u);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());

	log.reply_after_us = RADIANT_TRANSFER_SLOT_REPLY_US;
	log.reply_ch = 1u;
	log.reply_follow_on_us = (uint16_t)(RADIANT_TRANSFER_REPLY_US +
					    RADIANT_TRANSFER_ACK_GUARD_US + 150u);
	log.ack_window_after_us = RADIANT_TRANSFER_REPLY_US;
	air_frame_for(1u, heard_at);

	fake_radio_advance_to(tx_at + RADIANT_TRANSFER_REPLY_US + 1000u);

	zassert_equal(0u, log.missed_count[1]);
	zassert_equal(3u, fake_radio_arm_count());
	zassert_equal(FAKE_RADIO_ARM_TX, fake_radio_arm(1u)->kind);
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(1u)->rc);
	zassert_equal(tx_at, fake_radio_arm(1u)->t_sync_at);
	zassert_true(fake_radio_arm(1u)->from_callback);
	zassert_equal(FAKE_RADIO_ARM_RX, fake_radio_arm(2u)->kind);
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(2u)->rc);
	zassert_equal(tx_at + RADIANT_TRANSFER_REPLY_US - 250u,
		      fake_radio_arm(2u)->t_open);
	zassert_true(fake_radio_arm(2u)->from_callback);

	finish();
}

/* The control: the same exchange with no reserve. Nothing is held for the
 * command, so a backend this far inside its placement lead cannot serve it,
 * and the scheduler must say so (MISSED) rather than ask and be refused. */
ZTEST(radiant_sched, test_a_near_transmit_with_no_reserve_is_still_missed)
{
	radiant_time_t open;
	radiant_time_t heard_at;

	arbitrated_leads();
	bring_up();
	open = radiant_radio_now() + 100000u;
	heard_at = open + 200u;

	log.follow_on_us[1] = 0u;
	post_track(1u, open, open + 400u);
	zassert_ok(radiant_sched_tick());

	log.reply_after_us = RADIANT_TRANSFER_SLOT_REPLY_US;
	log.reply_ch = 1u;
	air_frame_for(1u, heard_at);

	fake_radio_advance_to(heard_at + RADIANT_TRANSFER_SLOT_REPLY_US + 1000u);

	zassert_equal(1u, log.missed_count[1]);
	zassert_equal(0u, log.n_tx);
	zassert_equal(1u, fake_radio_arm_count());

	finish();
}

/* A reserve describes a grant the backend holds only while the completion's
 * callback runs, and only if the operation completed. A transmit posted from
 * thread context inside the stale interval must be MISSED against the
 * fresh-reservation lead, not armed at the in-grant lead for the backend to
 * refuse. how: 0 = DENIED terminal, 1 = ABORTED terminal, 2 = cancelled
 * (abort_armed), 3 = radiant_sched_reset(), 4 = completed normally but the
 * callback has returned.
 *
 * WHAT THESE DO AND DO NOT PROVE (review 2026-10-31, E1-1/E2-1). The probe is
 * posted from THREAD context, and in_reserve() returns false whenever
 * !in_radio_cb - so every case here exercises that gate only. Deleting the
 * reserve clears in end_armed() fails none of them; reserve_from_done_case()
 * below posts from INSIDE done(), where those clears are observable. Cases 2
 * and 3 are equivalent mutants of their clears (every arm overwrites
 * reserve_end first) and stay as gate tests. */
static void stale_reserve_case(int how)
{
	struct radiant_sched_tx t;
	radiant_time_t          open;
	radiant_time_t          close;
	radiant_time_t          at;

	arbitrated_leads();
	bring_up();
	open = radiant_radio_now() + 100000u;
	close = open + 400u;

	log.follow_on_us[1] = 4150u;
	if (how == 0) {
		fake_radio_force_next_terminal(RADIANT_RADIO_STATUS_DENIED);
	} else if (how == 1) {
		fake_radio_force_next_terminal(RADIANT_RADIO_STATUS_ABORTED);
	}
	post_track(1u, open, close);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());

	if (how <= 1 || how == 4) {
		fake_radio_advance_past_close(close);
	} else {
		fake_radio_advance_to(open + 100u);
		if (how == 2) {
			zassert_ok(radiant_sched_cancel(1u));
		} else {
			radiant_sched_reset();
		}
	}

	/* Well inside the 4150 us the window reserved, well outside 200 us. */
	at = radiant_radio_now() + 1000u;
	tx_req_init(&t, 2u, at);
	zassert_ok(radiant_sched_request_tx(2u, &t));
	zassert_ok(radiant_sched_tick());

	zassert_equal(1u, fake_radio_arm_count(), "case %d", how);
	zassert_equal(1u, log.missed_count[2], "case %d", how);

	finish();
}

ZTEST(radiant_sched, test_a_reserve_does_not_outlive_a_denied_operation)
{
	stale_reserve_case(0);
}

ZTEST(radiant_sched, test_a_reserve_does_not_outlive_an_aborted_operation)
{
	stale_reserve_case(1);
}

ZTEST(radiant_sched, test_a_reserve_does_not_outlive_a_cancel)
{
	stale_reserve_case(2);
}

ZTEST(radiant_sched, test_a_reserve_does_not_outlive_a_reset)
{
	stale_reserve_case(3);
}

ZTEST(radiant_sched, test_a_reserve_does_not_outlive_its_callback)
{
	stale_reserve_case(4);
}

/* The same claim made where it can fail: the follow-on posted from INSIDE the
 * terminal's done(), which runs with in_radio_cb true. how: 0 DENIED, 1
 * ABORTED, 2 completed (the positive control - without it a rig that never
 * arms would pass 0 and 1 vacuously, which is how the thread-context cases
 * pass today). Review 2026-10-31, E1-1. */
static void reserve_from_done_case(int how)
{
	radiant_time_t open;
	radiant_time_t close;

	arbitrated_leads();
	bring_up();
	open = radiant_radio_now() + 100000u;
	close = open + 400u;
	log.follow_on_us[1] = 4150u;
	if (how == 0) {
		fake_radio_force_next_terminal(RADIANT_RADIO_STATUS_DENIED);
	} else if (how == 1) {
		fake_radio_force_next_terminal(RADIANT_RADIO_STATUS_ABORTED);
	}
	log.tx_from_done = true;
	log.tx_from_done_ch = 1u;
	log.tx_from_done_why = (how == 0) ? RADIANT_SCHED_DONE_DENIED :
			       (how == 1) ? RADIANT_SCHED_DONE_ABORTED :
					    RADIANT_SCHED_DONE_OK;
	post_track(1u, open, close);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());

	fake_radio_advance_past_close(close);
	zassert_false(log.tx_from_done, "case %d", how);

	if (how == 2) {
		zassert_equal(2u, fake_radio_arm_count());
		zassert_equal(FAKE_RADIO_ARM_TX, fake_radio_arm(1u)->kind);
		zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(1u)->rc);
		zassert_true(fake_radio_arm(1u)->from_callback);
		fake_radio_advance_past_tx(fake_radio_arm(1u)->t_sync_at);
		zassert_equal(0u, log.missed_count[2]);
	} else {
		zassert_equal(1u, fake_radio_arm_count(), "case %d", how);
		zassert_equal(1u, log.missed_count[2], "case %d", how);
	}
	finish();
}

ZTEST(radiant_sched, test_a_denied_windows_done_cannot_arm_into_its_reserve)
{
	reserve_from_done_case(0);
}

ZTEST(radiant_sched, test_an_aborted_windows_done_cannot_arm_into_its_reserve)
{
	reserve_from_done_case(1);
}

ZTEST(radiant_sched, test_a_completed_windows_done_arms_into_its_reserve)
{
	reserve_from_done_case(2);
}

#if defined(CONFIG_RADIANT_SCHED_HELD_RESERVE)
/*
 * EC plan 3a attribution: "follow-ons do not chain" (caps.follow_on_held_only,
 * the MPSL gate). The slave-command exchange of
 * test_follow_ons_inside_the_reserve_use_the_in_grant_lead, with the backend
 * holding air only to held_until. how: 0 = capability on, held air ends before
 * the command (MISSED, nothing armed); 1 = on, held air covers the exchange
 * (the positive control: armed as before); 2 = off, the same short held air
 * (armed at the in-grant lead, then refused EDENIED as a backend without held
 * air would: DENIED, the pre-3a attribution, unchanged for cc26xx).
 */
static void held_reserve_case(int how)
{
	radiant_time_t open;
	radiant_time_t heard_at;
	radiant_time_t tx_at;

	arbitrated_leads();
	fake_radio_caps_mut()->follow_on_held_only = (how != 2);
	bring_up();
	open = radiant_radio_now() + 100000u;
	heard_at = open + 200u;
	tx_at = heard_at + (radiant_time_t)RADIANT_TRANSFER_SLOT_REPLY_US;

	log.follow_on_us[1] = 4150u;
	post_track(1u, open, open + 400u);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());

	/* The grant: to the window's frame tail, or through the whole exchange. */
	fake_radio_set_held_until((how == 1) ? tx_at + RADIANT_TRANSFER_REPLY_US + 1000u
					     : open + 400u + 400u);
	log.reply_after_us = RADIANT_TRANSFER_SLOT_REPLY_US;
	log.reply_ch = 1u;
	log.reply_follow_on_us = (uint16_t)(RADIANT_TRANSFER_REPLY_US +
					    RADIANT_TRANSFER_ACK_GUARD_US + 150u);
	log.ack_window_after_us = RADIANT_TRANSFER_REPLY_US;
	if (how == 2) {
		fake_radio_force_next_arm(RADIANT_RADIO_EDENIED);
	}
	air_frame_for(1u, heard_at);

	fake_radio_advance_to(tx_at + RADIANT_TRANSFER_REPLY_US + 1000u);

	if (how == 0) {
		zassert_equal(1u, log.missed_count[1], "a command past held air was not MISSED");
		zassert_equal(0u, log.denied_count[1], NULL);
		zassert_equal(1u, fake_radio_arm_count(), "armed past held air");
	} else if (how == 1) {
		zassert_equal(0u, log.missed_count[1]);
		zassert_equal(3u, fake_radio_arm_count());
		zassert_equal(FAKE_RADIO_ARM_TX, fake_radio_arm(1u)->kind);
		zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(1u)->rc);
		zassert_equal(tx_at, fake_radio_arm(1u)->t_sync_at);
		zassert_equal(FAKE_RADIO_ARM_RX, fake_radio_arm(2u)->kind);
		zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(2u)->rc);
	} else {
		zassert_equal(0u, log.missed_count[1], NULL);
		zassert_equal(1u, log.denied_count[1], "the refusal was not DENIED");
		zassert_equal(2u, fake_radio_arm_count());
		zassert_equal(FAKE_RADIO_ARM_TX, fake_radio_arm(1u)->kind);
		zassert_equal(RADIANT_RADIO_EDENIED, fake_radio_arm(1u)->rc);
	}
	fake_radio_set_held_until(0u);
	finish();
}

ZTEST(radiant_sched, test_a_follow_on_past_held_air_is_missed)
{
	held_reserve_case(0);
}

ZTEST(radiant_sched, test_a_follow_on_inside_held_air_is_armed)
{
	held_reserve_case(1);
}

ZTEST(radiant_sched, test_without_held_only_a_follow_on_is_still_denied)
{
	held_reserve_case(2);
}
#endif /* CONFIG_RADIANT_SCHED_HELD_RESERVE */

#if defined(CONFIG_RADIANT_SCHED_TX_SHORT_LEAD)
/* EC plan 3a: the MPSL gate's short transmit lead, ARM_LEAD_US (368) on top of
 * SHORT_LEAD_US + HEAD_MARGIN_US (3000 + 250). */
#define TEST_TX_SHORT_LEAD_US 3618u
/* A 120 Hz master's period (ANT period 273), and how many slots are run. */
#define TEST_120HZ_PERIOD_US 8333u
#define TEST_120HZ_SLOTS     10u

/* A master that posts each slot's transmit one period ahead, as a fast master
 * does. Returns how many went out. */
static uint32_t fast_master_run(uint16_t tx_lead_us)
{
	arbitrated_leads();
	fake_radio_caps_mut()->min_arm_lead_tx_us = tx_lead_us;
	bring_up();
	for (uint32_t k = 0u; k < TEST_120HZ_SLOTS; k++) {
		struct radiant_sched_tx t;
		const radiant_time_t    at =
			radiant_radio_now() + TEST_120HZ_PERIOD_US;

		tx_req_init(&t, 2u, at);
		zassert_ok(radiant_sched_request_tx(2u, &t));
		zassert_ok(radiant_sched_tick());
		fake_radio_advance_to(at + 1000u);
	}
	return log.n_tx;
}

ZTEST(radiant_sched, test_a_120hz_master_keeps_its_slots_on_the_short_lead)
{
	zassert_equal(TEST_120HZ_SLOTS, fast_master_run(TEST_TX_SHORT_LEAD_US),
		      "a fast master lost slots on the short lead");
	zassert_equal(0u, log.missed_count[2], NULL);
	for (uint32_t i = 0u; i < fake_radio_arm_count(); i++) {
		zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_arm(i)->rc, "arm %u", i);
		zassert_false(fake_radio_arm(i)->inside_lead, "arm %u", i);
	}
	finish();
}

ZTEST(radiant_sched, test_a_120hz_master_misses_its_slots_on_the_full_lead)
{
	/* The control: the same master on the 24 ms placement lead alone. */
	zassert_equal(0u, fast_master_run(0u), NULL);
	zassert_equal(TEST_120HZ_SLOTS, log.missed_count[2], NULL);
	zassert_equal(0u, fake_radio_arm_count(), NULL);
	finish();
}

/* What a slow workload arms, compared between runs. */
struct slow_arm {
	enum fake_radio_arm_kind kind;
	int                      rc;
	radiant_time_t           t_arm;
	radiant_time_t           t_open;
	radiant_time_t           t_close;
	radiant_time_t           t_sync_at;
};

#define SLOW_ARMS_MAX 24u

/* A 4 Hz tracked channel and a 4 Hz master posted a period ahead, on an
 * arbitrated backend: nothing here is near enough to need the short lead. */
static uint32_t slow_run(uint16_t tx_lead_us, struct slow_arm *out)
{
	radiant_time_t open;
	radiant_time_t base;
	uint32_t       n;

	fake_radio_reset();
	memset(&log, 0, sizeof(log));
	build_filters();
	arbitrated_leads();
	fake_radio_caps_mut()->min_arm_lead_tx_us = tx_lead_us;
	bring_up();
	base = radiant_radio_now();
	open = base + 100000u;
	log.repost = true;
	log.repost_mask = 1u << 1;
	log.next_open[1] = open;
	post_track(1u, open, open + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	for (uint32_t k = 0u; k < 4u; k++) {
		struct radiant_sched_tx t;
		const radiant_time_t    at = radiant_radio_now() + TEST_PERIOD_US;

		tx_req_init(&t, 2u, at);
		zassert_ok(radiant_sched_request_tx(2u, &t));
		zassert_ok(radiant_sched_tick());
		fake_radio_advance_to(at + 1000u);
	}
	n = fake_radio_arm_count();
	zassert_true(n <= SLOW_ARMS_MAX, NULL);
	for (uint32_t i = 0u; i < n; i++) {
		const struct fake_radio_arm *a = fake_radio_arm(i);

		/* Relative to the run's start, so two runs compare. */
		out[i].kind = a->kind;
		out[i].rc = a->rc;
		out[i].t_arm = a->t_arm - base;
		out[i].t_open = (a->t_open != 0u) ? a->t_open - base : 0u;
		out[i].t_close = (a->t_close != 0u) ? a->t_close - base : 0u;
		out[i].t_sync_at = (a->t_sync_at != 0u) ? a->t_sync_at - base : 0u;
	}
	zassert_equal(0u, log.missed_count[1], NULL);
	zassert_equal(0u, log.missed_count[2], NULL);
	finish();
	return n;
}

ZTEST(radiant_sched, test_the_short_lead_leaves_slow_channels_alone)
{
	static struct slow_arm full[SLOW_ARMS_MAX];
	static struct slow_arm shrt[SLOW_ARMS_MAX];
	const uint32_t         n_full = slow_run(0u, full);
	const uint32_t         n_shrt = slow_run(TEST_TX_SHORT_LEAD_US, shrt);

	zassert_true(n_full >= 8u, "the workload armed too little to compare");
	zassert_equal(n_full, n_shrt, "the short lead changed what was armed");
	for (uint32_t i = 0u; i < n_full; i++) {
		zassert_mem_equal(&full[i], &shrt[i], sizeof(full[i]),
				  "arm %u moved with the short lead", i);
	}
}
#endif /* CONFIG_RADIANT_SCHED_TX_SHORT_LEAD */

#if defined(CONFIG_RADIANT_SCHED_RX_SHORT_LEAD)
/* ADR 0021 decision 16: a tracked window posted one 120 Hz period ahead, for ten
 * slots, with or without a scan pending. Returns how many windows were armed. */
static uint32_t fast_slave_run(uint16_t rx_lead_us, bool scan)
{
	uint32_t n = 0u;

	arbitrated_leads();
	fake_radio_caps_mut()->min_arm_lead_rx_us = rx_lead_us;
	bring_up();
	if (scan) {
		struct radiant_sched_rx r;

		rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH),
			    search_filter, 8u, radiant_radio_now(),
			    RADIANT_TIME_NEVER);
		zassert_ok(radiant_sched_request_rx(3u, &r));
	}
	for (uint32_t k = 0u; k < TEST_120HZ_SLOTS; k++) {
		const radiant_time_t open = radiant_radio_now() + TEST_120HZ_PERIOD_US;

		post_track(1u, open, open + TEST_WINDOW_US);
		zassert_ok(radiant_sched_tick());
		fake_radio_advance_to(open + TEST_WINDOW_US + 100u);
	}
	for (uint32_t i = 0u; i < fake_radio_arm_count(); i++) {
		const struct fake_radio_arm *a = fake_radio_arm(i);

		n += (a->rc == RADIANT_RADIO_OK_RC &&
		      a->t_close - a->t_open <= TEST_WINDOW_US) ? 1u : 0u;
	}
	return n;
}

ZTEST(radiant_sched, test_a_120hz_slave_keeps_its_slots_on_the_short_lead)
{
	zassert_equal(TEST_120HZ_SLOTS, fast_slave_run(TEST_TX_SHORT_LEAD_US, false));
	zassert_equal(0u, log.missed_count[1], NULL);
	zassert_equal(TEST_TX_SHORT_LEAD_US, radiant_sched_rx_lead_us(), NULL);
	finish();
}

ZTEST(radiant_sched, test_a_120hz_slave_misses_its_slots_on_the_full_lead)
{
	/* The control. */
	zassert_equal(0u, fast_slave_run(0u, false), NULL);
	zassert_equal(radiant_radio_caps_get()->min_arm_lead_us,
		      radiant_sched_rx_lead_us(), NULL);
	finish();
}

ZTEST(radiant_sched, test_a_pending_scan_keeps_the_full_receive_lead)
{
	(void)fast_slave_run(TEST_TX_SHORT_LEAD_US, true);
	zassert_equal(radiant_radio_caps_get()->min_arm_lead_us,
		      radiant_sched_rx_lead_us(), "the short lead beside a scan");
	finish();
}
#endif /* CONFIG_RADIANT_SCHED_RX_SHORT_LEAD */

/* Eight sensors plus a continuous search, with the first pair swept across
 * the merge/serial-arm boundary. Compare the former 1960 us grant metadata
 * with the full 4150 us exchange: on a direct backend neither extends RX or
 * takes scan time. This deliberately does not claim MPSL coexistence or RF
 * loss performance. Print actual granted listening time for timing A/B runs. */
ZTEST(radiant_sched, test_eight_sensors_and_scan_bound_the_reserve_and_dispatch_cost)
{
	uint64_t min_listen = UINT64_MAX;
	uint64_t max_listen = 0u;
	uint64_t reference = 0u;
	const uint16_t reserves[] = {1960u, 4150u};

	for (uint32_t delta = 0u; delta <= 1000u; delta += 25u) {
		for (uint8_t variant = 0u; variant < 2u; variant++) {
			struct radiant_sched_rx r;
			sched_before(NULL);
			bring_up();
			fake_radio_caps_mut()->min_arm_lead_us = TEST_NRF52840_ARM_LEAD_US;
			radiant_time_t base = radiant_radio_now() + 100000u;
			log.repost = true;
			log.repost_mask = 0xffu;
			log.scan_measure_end = base + 2u * (radiant_time_t)TEST_PERIOD_US - 50000u;
			for (uint8_t ch = 0u; ch < 8u; ch++) {
				log.follow_on_us[ch] = reserves[variant];
				radiant_time_t open = base + (ch == 1u ? delta : ch * 20000u);
				log.next_open[ch] = open;
				rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING),
					    &track_filter[ch], 1u, open, open + TEST_WINDOW_US);
				r.follow_on_us = reserves[variant];
				zassert_ok(radiant_sched_request_rx(ch, &r));
				for (uint8_t cycle = 0u; cycle < 2u; cycle++) {
					air_frame_for(ch, open + TEST_WINDOW_US / 2u +
						      cycle * (radiant_time_t)TEST_PERIOD_US);
				}
			}
			rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH),
				    search_filter, 8u, base - 50000u, RADIANT_TIME_NEVER);
			r.chunk_us = 260000u;
			zassert_ok(radiant_sched_request_rx(31u, &r));
			zassert_ok(radiant_sched_tick());
			fake_radio_advance_to(base + 2u * (radiant_time_t)TEST_PERIOD_US - 50000u);
			zassert_equal(16u, log.n_rx, "delta=%u reserve=%u", delta, reserves[variant]);
			zassert_equal(0u, radiant_sched_stats_get()->missed);
			if (variant == 0u) {
				reference = log.scan_listen_us;
			} else {
				zassert_equal(reference, log.scan_listen_us);
			}
			if (log.scan_listen_us < min_listen) {
				min_listen = log.scan_listen_us;
			}
			if (log.scan_listen_us > max_listen) {
				max_listen = log.scan_listen_us;
			}
			assert_every_window_bounded();
			finish();
		}
	}
	printk("timing-cost: 8 sensors + scan, 41 phases x 2 reserves, slack=%u us, "
	       "scan-listening=%u..%u us per %u us; zero RX loss/missed slots\n",
	       RADIANT_SCHED_DISPATCH_SLACK_US, (uint32_t)min_listen,
	       (uint32_t)max_listen, 2u * TEST_PERIOD_US);
}

/* CRC failures reach only the channel that asked for them, per-channel even
 * though the HAL flag is per-window. A 3-byte search address triggers the
 * matcher on noise several times a second on a quiet bench, so this keeps
 * radiant_search.c able to rank/gate on CRC - why the flag is off by default. */
ZTEST(radiant_sched, test_crc_failures_are_delivered_only_when_asked_for)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;
	radiant_time_t          open;
	radiant_time_t          close;

	bring_up();
	t0 = radiant_radio_now();
	open = t0 + 100000u;
	close = open + 100000u;

	post_track(0u, open, close);
	zassert_ok(radiant_sched_tick());
	fake_radio_air_noise(open + 1000u, open + 50000u, 6u,
			     FAKE_RADIO_RSSI_NOISE_DBM);
	fake_radio_advance_past_close(close);

	zassert_equal(0u, log.n_rx);
	zassert_equal(6u, fake_radio_stats()->crc_fail_suppressed);
	zassert_equal(1u, log.ok_count[0]);

	/* The same noise, with the flag set. */
	open = radiant_radio_now() + 100000u;
	close = open + 100000u;
	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING), &track_filter[0],
		    1u, open, close);
	r.report_crc_fail = true;
	zassert_ok(radiant_sched_request_rx(0u, &r));
	zassert_ok(radiant_sched_tick());
	fake_radio_air_noise(open + 1000u, open + 50000u, 6u,
			     FAKE_RADIO_RSSI_NOISE_DBM);
	fake_radio_advance_past_close(close);

	zassert_equal(6u, log.n_rx, "got %u", log.n_rx);
	zassert_equal(RADIANT_RADIO_STATUS_CRC_FAIL, log.rx[0].status);
	zassert_equal(0u, log.rx[0].ch);

	assert_every_window_bounded();
	finish();
}

/* ---------------------------------------------------------------------------
 * Argument checking
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_sched, test_malformed_requests_are_rejected_at_the_door)
{
	struct radiant_sched_rx r;
	struct radiant_sched_tx t;
	radiant_time_t          t0;

	bring_up();
	t0 = radiant_radio_now();

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING), &track_filter[0],
		    1u, t0 + 1000u, t0 + 2000u);
	zassert_equal(RADIANT_RADIO_EINVAL,
		      radiant_sched_request_rx((uint8_t)RADIANT_SCHED_MAX_CHANNELS, &r));
	zassert_equal(RADIANT_RADIO_EINVAL, radiant_sched_request_rx(0u, NULL));

	r.fmt = NULL;
	zassert_equal(RADIANT_RADIO_EINVAL, radiant_sched_request_rx(0u, &r));

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING), &track_filter[0],
		    0u, t0 + 1000u, t0 + 2000u);
	zassert_equal(RADIANT_RADIO_EINVAL, radiant_sched_request_rx(0u, &r));

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING), &track_filter[0],
		    (uint8_t)(RADIANT_SCHED_MAX_FILTERS + 1u), t0 + 1000u, t0 + 2000u);
	zassert_equal(RADIANT_RADIO_EINVAL, radiant_sched_request_rx(0u, &r));

	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING), &track_filter[0],
		    1u, t0 + 2000u, t0 + 1000u);
	zassert_equal(RADIANT_RADIO_EINVAL, radiant_sched_request_rx(0u, &r));

	memset(&t, 0, sizeof(t));
	t.fmt = radiant_frame_format(RADIANT_FRAME_CFG_TRACKING);
	t.t_sync_at = t0 + 100000u;
	zassert_equal(RADIANT_RADIO_EINVAL, radiant_sched_request_tx(0u, &t));

	/* A transmit with no address is malformed and refused here rather than
	 * passed down: on nRF the address is a register index the previous
	 * operation loaded, so a backend handed one would emit a well-formed
	 * frame addressed to whichever device was last listened for. */
	tx_req_init(&t, 0u, t0 + 100000u);
	t.addr_len = 0u;
	zassert_equal(RADIANT_RADIO_EINVAL, radiant_sched_request_tx(0u, &t));

	/* And one whose length disagrees with its format: the search geometry's
	 * 3-byte address posted against the 5-byte tracking format. */
	t.addr_len = 3u;
	zassert_equal(RADIANT_RADIO_EINVAL, radiant_sched_request_tx(0u, &t));

	tx_req_init(&t, 0u, RADIANT_TIME_NEVER);
	zassert_equal(RADIANT_RADIO_EINVAL, radiant_sched_request_tx(0u, &t));

	zassert_equal(0u, fake_radio_arm_count());
	zassert_false(radiant_sched_pending(0u));

	finish();
}

/* ---------------------------------------------------------------------------
 * Schedule shape: what the arbitrated lead costs the search (ADR 0018) and two
 * tracked channels (R1)
 *
 * The fake radio has no grant, extension or session model, so these fold what
 * the SCHEDULER asks for: the scan's arms against the tracked period. Every
 * candidate in docs/evidence/adr18-eval/ asserts its prediction through them.
 * ---------------------------------------------------------------------------
 */

#define SHAPE_WINDOW_US   TEST_WINDOW_US
#define SHAPE_SKIP        3u   /* the first periods are start-up, not shape */
#define SHAPE_LEAD_MPSL   24418u /* PLACE_LEAD 24000 + HEAD_MARGIN 250 + ARM 168 */
#define SHAPE_MAXWIN_MPSL 93000u /* MAX_WINDOW_US: 100 ms less grant overhead */

BUILD_ASSERT(SHAPE_BINS * 8u >= SHAPE_PERIOD_US / SHAPE_BIN_US);

struct deaf_shape {
	uint32_t deaf_us;        /* never-listened phases, folded over all periods */
	uint32_t listened_us;    /* mean scan time per period */
	uint32_t longest_gap_us; /* the widest circular deaf run, folded */
	bool     gap_moves;      /* the widest gap's position differs period to period */
	uint8_t  aborted;        /* scan chunks aborted (the fold would over-count) */
};

/* Called from on_armed for the scan channel. */
static void shape_note(radiant_time_t open, radiant_time_t close)
{
	for (radiant_time_t t = open; t < close; t += SHAPE_BIN_US) {
		uint32_t off = (uint32_t)(t - shape.origin);
		uint32_t period = off / SHAPE_PERIOD_US;
		uint32_t bin = (off % SHAPE_PERIOD_US) / SHAPE_BIN_US;

		if (t < shape.origin || period >= SHAPE_PERIODS || bin >= SHAPE_BINS) {
			continue;
		}
		if (period >= SHAPE_SKIP) {
			shape.bins[period][bin / 8u] |= (uint8_t)BIT(bin % 8u);
			shape.fold[bin / 8u] |= (uint8_t)BIT(bin % 8u);
		}
	}
}

/* Where the widest deaf run in a bin set starts, and how wide it is. Circular:
 * a run across the wrap is one run. */
static void shape_longest_gap(const uint8_t *bins, uint32_t *start, uint32_t *width)
{
	uint32_t i;
	uint32_t best = 0u;
	uint32_t best_at = 0u;
	uint32_t run = 0u;
	uint32_t run_at = 0u;

	for (i = 0u; i < 2u * SHAPE_BINS; i++) {
		uint32_t b = i % SHAPE_BINS;
		bool heard = (bins[b / 8u] & BIT(b % 8u)) != 0u;

		if (heard) {
			run = 0u;
			continue;
		}
		if (run == 0u) {
			run_at = b;
		}
		run++;
		if (run > best && run <= SHAPE_BINS) {
			best = run;
			best_at = run_at;
		}
	}
	*start = best_at;
	*width = best;
}

#if defined(CONFIG_RADIANT_SCHED_BOOKING)
/* ADR 0018 (d2): when non-zero, the shape and R1 helpers run on a booking
 * backend with this elastic lead. */
static uint16_t shape_el_lead;
static uint16_t shape_tail;
/* R1 with a search running beside the pair. */
static bool r1_with_scan;
#endif

static void measure_deaf_shape(uint8_t n_tracked, uint32_t lead_us, uint32_t in_grant_us,
			       uint32_t max_window_us, struct deaf_shape *out)
{
	struct radiant_sched_rx r;
	radiant_time_t          t0;
	uint32_t                listened_bins = 0u;
	uint32_t                gap_at_first = 0u;
	uint32_t                width;
	uint32_t                start;

	memset(&shape, 0, sizeof(shape));
	memset(out, 0, sizeof(*out));
	fake_radio_caps_mut()->min_arm_lead_us = (uint16_t)lead_us;
	fake_radio_caps_mut()->min_arm_lead_in_grant_us = (uint16_t)in_grant_us;
	fake_radio_caps_mut()->max_window_us = max_window_us;
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	fake_radio_caps_mut()->booking = (shape_el_lead != 0u);
	fake_radio_caps_mut()->min_arm_lead_elastic_us = shape_el_lead;
	fake_radio_caps_mut()->scan_tail_us = shape_tail;
#endif
	bring_up();

	t0 = radiant_radio_now() + 3u * SHAPE_PERIOD_US;
	shape.origin = t0;
	shape.active = true;

	/* Tracked channels re-post from done() like radiant_channel.c, evenly
	 * spread through the period - the worst case for a gap filler, and the
	 * one a Zwift plus self-channel session tends towards as crystals drift. */
	log.repost = true;
	log.repost_period_us = SHAPE_PERIOD_US;
	log.repost_window_us = SHAPE_WINDOW_US;
	log.repost_mask = (uint32_t)BIT_MASK(n_tracked);
	for (uint8_t ch = 0u; ch < n_tracked; ch++) {
		log.next_open[ch] = t0 + ((radiant_time_t)ch * SHAPE_PERIOD_US) / n_tracked;
		post_track(ch, log.next_open[ch],
			   log.next_open[ch] + (radiant_time_t)SHAPE_WINDOW_US);
	}

	/* One standing scan, one dwell per chunk, as api_post_search_window(). */
	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), search_filter, 8u,
		    t0, RADIANT_TIME_NEVER);
	r.chunk_us = 260000u;
	zassert_ok(radiant_sched_request_rx(SHAPE_SCAN_CH, &r));
	zassert_ok(radiant_sched_tick());

	/* A period at a time: fake_radio_advance_to() has a livelock budget. */
	for (uint32_t k = 0u; k < SHAPE_PERIODS + 1u; k++) {
		fake_radio_advance_to(t0 + (radiant_time_t)(k + 1u) * SHAPE_PERIOD_US);
	}
	shape.active = false;

	for (uint32_t i = 0u; i < SHAPE_BINS; i++) {
		if ((shape.fold[i / 8u] & BIT(i % 8u)) != 0u) {
			listened_bins++;
		}
	}
	out->deaf_us = (SHAPE_BINS - listened_bins) * SHAPE_BIN_US;

	shape_longest_gap(shape.fold, &start, &width);
	out->longest_gap_us = width * SHAPE_BIN_US;

	/* The per-period listened time and whether the gap moves period to period. */
	{
		uint64_t listened = 0u;
		uint32_t n_periods = 0u;

		for (uint32_t p = SHAPE_SKIP; p < SHAPE_PERIODS; p++) {
			uint32_t n = 0u;

			for (uint32_t i = 0u; i < SHAPE_BINS; i++) {
				if ((shape.bins[p][i / 8u] & BIT(i % 8u)) != 0u) {
					n++;
				}
			}
			listened += (uint64_t)n * SHAPE_BIN_US;
			n_periods++;
			shape_longest_gap(shape.bins[p], &start, &width);
			if (p == SHAPE_SKIP) {
				gap_at_first = start;
			} else if (start != gap_at_first) {
				/* A different widest gap in a later period. Only
				 * a gap wider than a bin counts: a tie between
				 * equal gaps must not read as movement. */
				if (width > 10u) {
					out->gap_moves = true;
				}
			}
		}
		out->listened_us = (uint32_t)(listened / n_periods);
	}

	out->aborted = (log.aborted_count[SHAPE_SCAN_CH] > 0xFFu)
			       ? 0xFFu
			       : (uint8_t)log.aborted_count[SHAPE_SCAN_CH];

	log.repost = false;
	log.repost_period_us = 0u;
	log.repost_window_us = 0u;
	zassert_ok(radiant_sched_cancel(SHAPE_SCAN_CH));
	/* The tracked channels' last re-posts are still pending: let them end. */
	fake_radio_advance_to(radiant_radio_now() + 2u * SHAPE_PERIOD_US);
	finish();
}

static void report_shape(const char *what, uint8_t n, const struct deaf_shape *d)
{
	TC_PRINT("deaf-shape %s n=%u: deaf=%u.%u%% (%u us never listened of %u) listened=%u us/period "
		 "longest_gap=%u us moves=%d aborted=%u\n",
		 what, n, (d->deaf_us * 100u) / SHAPE_PERIOD_US,
		 (d->deaf_us * 1000u / SHAPE_PERIOD_US) % 10u, d->deaf_us, SHAPE_PERIOD_US,
		 d->listened_us, d->longest_gap_us, d->gap_moves, d->aborted);
}

ZTEST(radiant_sched, test_under_arbitration_search_deafness_is_at_most_three_leads)
{
	struct deaf_shape d;

	measure_deaf_shape(1u, SHAPE_LEAD_MPSL, 200u, SHAPE_MAXWIN_MPSL, &d);
	report_shape("mpsl", 1u, &d);

	/* The ceiling today: three leads, the tracked window and the small
	 * software slack and tail the scheduler charges each edge. */
	zassert_true(d.deaf_us <= 3u * SHAPE_LEAD_MPSL + SHAPE_WINDOW_US + 3u * 1500u,
		     "deaf %u us", d.deaf_us);
	zassert_true(d.deaf_us >= 2u * SHAPE_LEAD_MPSL, "deaf %u us", d.deaf_us);
	zassert_false(d.gap_moves);
	zassert_equal(0u, d.aborted);
}

/* The control: a backend that needs only a peripheral's lead (the direct
 * backend's own 168 us class) has a scan that listens to essentially every phase
 * despite the same tracked channel. That difference is the whole of ADR 0018. */
ZTEST(radiant_sched, test_with_a_direct_lead_search_deafness_is_under_one_percent)
{
	struct deaf_shape d;

	measure_deaf_shape(1u, 200u, 0u, 0u, &d);
	report_shape("direct", 1u, &d);

	zassert_true(d.deaf_us < SHAPE_PERIOD_US / 100u,
		     "deaf %u us of %u", d.deaf_us, SHAPE_PERIOD_US);
}

/* The deaf fraction by tracked-channel count: 1, 2, 4 and 8, the last being
 * Zwift's four plus self channels. Pins today's numbers (in the test log) and
 * the ceiling a design must beat. Each extra channel adds two leads per period
 * (the band after its slot and the one before it). */
ZTEST(radiant_sched, test_deaf_fraction_by_tracked_channel_count)
{
	static const uint8_t counts[] = {1u, 2u, 4u, 8u};

	for (size_t i = 0u; i < ARRAY_SIZE(counts); i++) {
		struct deaf_shape d;
		uint8_t n = counts[i];
		uint32_t ceiling = (2u * n + 1u) * (SHAPE_LEAD_MPSL + 1500u) +
				   n * SHAPE_WINDOW_US;

		/* The whole period, as the fold counts it: the last bin is
		 * partial but counted whole. */
		if (ceiling > SHAPE_BINS * SHAPE_BIN_US) {
			ceiling = SHAPE_BINS * SHAPE_BIN_US;
		}
		sched_before(NULL);
		measure_deaf_shape(n, SHAPE_LEAD_MPSL, 200u, SHAPE_MAXWIN_MPSL, &d);
		report_shape("mpsl", n, &d);
		zassert_true(d.deaf_us <= ceiling,
			     "n=%u deaf %u us ceiling %u", n, d.deaf_us, ceiling);
		zassert_true(d.listened_us + d.deaf_us / 2u <= SHAPE_PERIOD_US, "n=%u", n);
	}
}

/* R1: two tracked channels `offset_ms` apart. Records which slots each channel
 * gets under the arbitrated lead, so the chosen fix can flip the expectation. */
struct r1_result {
	uint32_t ok[2];
	uint32_t missed[2];
	uint32_t arms;
};

static void r1_measure(uint32_t offset_us, struct r1_result *out)
{
	radiant_time_t t0;
	const uint32_t periods = 12u;

	memset(out, 0, sizeof(*out));
	fake_radio_caps_mut()->min_arm_lead_us = (uint16_t)SHAPE_LEAD_MPSL;
	fake_radio_caps_mut()->min_arm_lead_in_grant_us = 200u;
	fake_radio_caps_mut()->max_window_us = SHAPE_MAXWIN_MPSL;
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	fake_radio_caps_mut()->booking = (shape_el_lead != 0u);
	fake_radio_caps_mut()->min_arm_lead_elastic_us = shape_el_lead;
	fake_radio_caps_mut()->scan_tail_us = shape_tail;
#endif
	bring_up();

	t0 = radiant_radio_now() + 3u * SHAPE_PERIOD_US;
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	if (r1_with_scan) {
		struct radiant_sched_rx sr;

		rx_req_init(&sr, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH),
			    search_filter, 8u, t0 - 2u * SHAPE_PERIOD_US,
			    RADIANT_TIME_NEVER);
		sr.chunk_us = 260000u;
		zassert_ok(radiant_sched_request_rx(SHAPE_SCAN_CH, &sr));
	}
#endif
	log.repost = true;
	log.repost_period_us = SHAPE_PERIOD_US;
	log.repost_window_us = SHAPE_WINDOW_US;
	log.repost_mask = 0x3u;
	for (uint8_t ch = 0u; ch < 2u; ch++) {
		log.next_open[ch] = t0 + (radiant_time_t)ch * offset_us;
		post_track(ch, log.next_open[ch],
			   log.next_open[ch] + (radiant_time_t)SHAPE_WINDOW_US);
	}
	zassert_ok(radiant_sched_tick());
	for (uint32_t k = 0u; k < periods; k++) {
		fake_radio_advance_to(t0 + (radiant_time_t)(k + 1u) * SHAPE_PERIOD_US);
	}
	for (uint8_t ch = 0u; ch < 2u; ch++) {
		out->ok[ch] = log.ok_count[ch];
		out->missed[ch] = log.missed_count[ch];
	}
	out->arms = fake_radio_arm_count();
	log.repost = false;
	log.repost_period_us = 0u;
	log.repost_window_us = 0u;
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	if (r1_with_scan) {
		zassert_ok(radiant_sched_cancel(SHAPE_SCAN_CH));
	}
#endif
	fake_radio_advance_to(radiant_radio_now() + 2u * SHAPE_PERIOD_US);
	finish();
}

/* The characterization: today's behaviour. Until ADR 0024 this was the "later
 * slot lost every period" shape from the 2026-10-31 review. With loser
 * alternation the later channel leads every other period and carries the
 * earlier one in the same window, so the later loses about half its slots and
 * never two in a row (never reaching RX_FAIL_TO_SEARCH). The booking path
 * (ADR 0018 d2 R1, test_d2_r1_both_slots_are_kept) keeps both. */
ZTEST(radiant_sched, test_r1_two_tracked_channels_inside_the_lead_today)
{
	static const struct {
		uint32_t offset_us;
		bool     later_served;
	} cases[] = {
		{1000u, true},   /* inside the merge span */
		{5000u, false},  /* 2.6-24.4 ms: inside the lead, past the merge span */
		{12000u, false},
		{24000u, false},
	};

	for (size_t i = 0u; i < ARRAY_SIZE(cases); i++) {
		struct r1_result r;

		sched_before(NULL);
		r1_measure(cases[i].offset_us, &r);
		TC_PRINT("r1-shape offset=%u us: ch0 ok=%u missed=%u ch1 ok=%u missed=%u "
			 "arms=%u\n", cases[i].offset_us, r.ok[0], r.missed[0], r.ok[1],
			 r.missed[1], r.arms);
		if (cases[i].later_served) {
			zassert_equal(0u, r.missed[0]);
			zassert_equal(0u, r.missed[1],
				      "offset %u us, missed %u", cases[i].offset_us, r.missed[1]);
		} else {
			/* Every other period the later channel leads and the
			 * earlier merges in behind it (rule 4 caps only the close
			 * side), so both are heard; in between, the earlier leads
			 * and the later is lost. 12 periods: about 6 lost, all on
			 * the later channel, never two in a row. Was >= 10. */
			zassert_equal(0u, r.missed[0], "offset %u us", cases[i].offset_us);
			zassert_true(r.missed[1] >= 5u && r.missed[1] <= 7u,
				     "offset %u us: later channel lost %u of 12",
				     cases[i].offset_us, r.missed[1]);
		}
	}
}

#if defined(CONFIG_RADIANT_SCHED_BOOKING)
/* ---------------------------------------------------------------------------
 * ADR 0018 candidate (d2): a booking backend (a second MPSL session).
 * docs/evidence/adr18-eval/d2.md.
 *
 * The fake models the booking (fake_radio_book_*): two request slots, a
 * booked arm at the in-grant lead, an elastic arm at the elastic lead, and
 * F2's layout B (a booking placed into air an armed elastic window already
 * covers is refused, and counted - a correct scheduler never does it).
 * ---------------------------------------------------------------------------
 */

/* D2_SCAN_LEAD_US 3000 + HEAD_MARGIN 250 + ARM_LEAD 168, the elastic lead the
 * MPSL gate advertises on nRF54L. */
#define SHAPE_EL_LEAD_D2 3418u
#define SHAPE_EL_LEAD_CONTENDED 16418u /* the elastic lead once Thread is felt */

/*
 * The per-channel cost the prediction rests on: the gap in front of a booked
 * window (book lead 1200 + dispatch 200 + BOOK_GAP 3000 + the search format's
 * frame tail, ~4.5 ms), the window itself, and the elastic lead behind it
 * (2.4 ms), plus 1.5 ms of slack per edge. Each max_window_us boundary costs
 * one elastic lead more.
 */
#define D2_PER_CH_US (4500u + SHAPE_EL_LEAD_D2 + 3000u)

ZTEST(radiant_sched, test_d2_deaf_fraction_by_tracked_channel_count)
{
	static const uint8_t counts[] = {1u, 2u, 4u, 8u};

	for (size_t i = 0u; i < ARRAY_SIZE(counts); i++) {
		struct deaf_shape d;
		uint8_t n = counts[i];
		uint32_t ceiling = n * (SHAPE_WINDOW_US + D2_PER_CH_US) +
				   3u * (SHAPE_EL_LEAD_D2 + 1500u);
		const struct fake_radio_book_stats *bs;

		sched_before(NULL);
		shape_el_lead = SHAPE_EL_LEAD_D2;
		measure_deaf_shape(n, SHAPE_LEAD_MPSL, 200u, SHAPE_MAXWIN_MPSL, &d);
		bs = fake_radio_book_stats();
		shape_el_lead = 0u;
		report_shape("d2", n, &d);
		TC_PRINT("d2-book n=%u: placed=%u hits=%u busy=%u near=%u denied=%u "
			 "layout_b=%u unbooked_fixed=%u missed0=%u\n", n, bs->placed,
			 bs->hits, bs->busy, bs->near, bs->denied, bs->layout_b,
			 bs->unbooked_fixed, log.missed_count[0]);
		zassert_true(d.deaf_us <= ceiling,
			     "n=%u deaf %u us ceiling %u", n, d.deaf_us, ceiling);
		zassert_equal(0u, bs->layout_b, "n=%u", n);
		for (uint8_t ch = 0u; ch < n; ch++) {
			zassert_equal(0u, log.missed_count[ch],
				      "n=%u ch %u lost %u", n, ch, log.missed_count[ch]);
			zassert_equal(0u, log.denied_count[ch], NULL);
		}
	}
}

/* Every tracked window after start-up goes through its booking, and the scan
 * runs up to the small gap before it rather than a lead before it. */
ZTEST(radiant_sched, test_d2_tracked_windows_are_armed_into_their_bookings)
{
	struct deaf_shape d;
	const struct fake_radio_book_stats *bs;
	uint32_t ok0;

	shape_el_lead = SHAPE_EL_LEAD_D2;
	measure_deaf_shape(1u, SHAPE_LEAD_MPSL, 200u, SHAPE_MAXWIN_MPSL, &d);
	bs = fake_radio_book_stats();
	shape_el_lead = 0u;
	ok0 = log.ok_count[0];
	TC_PRINT("d2-armed: ok0=%u hits=%u unbooked_fixed=%u listened=%u\n", ok0,
		 bs->hits, bs->unbooked_fixed, d.listened_us);
	zassert_true(bs->hits + 2u >= ok0, "%u of %u", bs->hits, ok0);
	/* Master listens ~70 % of a period; d2 must beat it by a wide margin. */
	zassert_true(d.listened_us > (SHAPE_PERIOD_US * 9u) / 10u, "listened %u us", d.listened_us);
}

/* R1: two tracked channels 2.6-24.4 ms apart keep both slots, with and without
 * a search beside them. The flip of test_r1_two_tracked_channels_inside_the_
 * lead_today. */
ZTEST(radiant_sched, test_d2_r1_both_slots_are_kept)
{
	static const uint32_t offsets[] = {1000u, 5000u, 12000u, 24000u};

	for (uint32_t scan = 0u; scan < 2u; scan++) {
		for (size_t i = 0u; i < ARRAY_SIZE(offsets); i++) {
			struct r1_result r;

			sched_before(NULL);
			shape_el_lead = SHAPE_EL_LEAD_D2;
			r1_with_scan = (scan != 0u);
			r1_measure(offsets[i], &r);
			TC_PRINT("d2-r1 scan=%u offset=%u us: ch0 ok=%u missed=%u ch1 "
				 "ok=%u missed=%u arms=%u r1cut=%u\n", scan, offsets[i],
				 r.ok[0], r.missed[0], r.ok[1], r.missed[1], r.arms,
				 radiant_sched_stats_get()->book_r1_cut);
			shape_el_lead = 0u;
			r1_with_scan = false;
			zassert_equal(0u, r.missed[0], "scan=%u offset %u", scan, offsets[i]);
			zassert_equal(0u, r.missed[1],
				      "scan=%u offset %u lost %u", scan, offsets[i], r.missed[1]);
			zassert_true(r.ok[0] >= 11u && r.ok[1] >= 11u,
				     "scan=%u offset %u ok %u/%u",
				     scan, offsets[i], r.ok[0], r.ok[1]);
			zassert_equal(0u, fake_radio_book_stats()->layout_b, NULL);
		}
	}
}

/* A booking the arbiter refuses costs that one slot, reported DENIED (as a
 * refused fresh request is today), never MISSED, and nothing else. */
ZTEST(radiant_sched, test_d2_a_refused_booking_costs_exactly_its_own_slot)
{
	struct r1_result r;

	shape_el_lead = SHAPE_EL_LEAD_D2;
	r1_with_scan = true;
	fake_radio_book_refuse_next(1u);
	r1_measure(120000u, &r);
	TC_PRINT("d2-refused: ch0 ok=%u missed=%u denied=%u ch1 ok=%u missed=%u "
		 "denied=%u\n", r.ok[0], r.missed[0], log.denied_count[0], r.ok[1],
		 r.missed[1], log.denied_count[1]);
	shape_el_lead = 0u;
	r1_with_scan = false;
	zassert_equal(0u, r.missed[0] + r.missed[1]);
	zassert_equal(1u, log.denied_count[0] + log.denied_count[1]);
	zassert_equal(1u, fake_radio_book_stats()->denied, NULL);
}

/*
 * A tracked slot depends on the core arming it inside its booking, and that
 * normally happens when the chunk in front of it ends. A chunk whose terminal
 * is late (its request refused late, the grant ended long after its close)
 * would hold the one operation slot past the booked start. The gate's timer
 * forces a pass a little before that start, and the chunk gives way.
 */
#define BOOK_DUE_BEFORE_OPEN_US 2340u

ZTEST(radiant_sched, test_d2_a_late_chunk_gives_way_at_the_booking_due)
{
	struct radiant_sched_rx sr;
	const uint32_t periods = 8u;
	radiant_time_t t0;

	fake_radio_caps_mut()->min_arm_lead_us = (uint16_t)SHAPE_LEAD_MPSL;
	fake_radio_caps_mut()->min_arm_lead_in_grant_us = 200u;
	fake_radio_caps_mut()->max_window_us = SHAPE_MAXWIN_MPSL;
	fake_radio_caps_mut()->booking = true;
	fake_radio_caps_mut()->min_arm_lead_elastic_us = SHAPE_EL_LEAD_D2;
	bring_up();
	/* The chunk in front of a booked window ends about 4.5 ms before it;
	 * 8 ms late is past the window's arm deadline. */
	fake_radio_set_rx_terminal_delay_us(8000u);

	t0 = radiant_radio_now() + 3u * SHAPE_PERIOD_US;
	rx_req_init(&sr, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), search_filter, 8u,
		    t0 - 2u * SHAPE_PERIOD_US, RADIANT_TIME_NEVER);
	sr.chunk_us = 260000u;
	zassert_ok(radiant_sched_request_rx(SHAPE_SCAN_CH, &sr));
	log.repost = true;
	log.repost_period_us = SHAPE_PERIOD_US;
	log.repost_window_us = SHAPE_WINDOW_US;
	log.repost_mask = 0x1u;
	log.next_open[0] = t0;
	post_track(0u, t0, t0 + (radiant_time_t)SHAPE_WINDOW_US);
	zassert_ok(radiant_sched_tick());

	for (uint32_t k = 0u; k < periods; k++) {
		radiant_time_t open = t0 + (radiant_time_t)k * SHAPE_PERIOD_US;

		fake_radio_advance_to(open - BOOK_DUE_BEFORE_OPEN_US);
		fake_radio_fire_book_due();
		fake_radio_advance_to(open + SHAPE_PERIOD_US / 2u);
	}
	TC_PRINT("d2-due: ok=%u missed=%u denied=%u saved=%u late=%u orphan=%u\n",
		 log.ok_count[0], log.missed_count[0], log.denied_count[0],
		 radiant_sched_stats_get()->book_saved,
		 radiant_sched_stats_get()->book_late,
		 radiant_sched_stats_get()->book_orphan);
	zassert_equal(0u, log.missed_count[0], "%u lost", log.missed_count[0]);
	zassert_true(log.ok_count[0] >= periods - 1u, "ok=%u", log.ok_count[0]);
	zassert_true(radiant_sched_stats_get()->book_saved >= periods - 1u,
		     "saved %u", radiant_sched_stats_get()->book_saved);
	zassert_equal(0u, radiant_sched_stats_get()->book_late, NULL);
	log.repost = false;
	zassert_ok(radiant_sched_cancel(SHAPE_SCAN_CH));
	fake_radio_restore_delays();
	fake_radio_advance_to(radiant_radio_now() + 2u * SHAPE_PERIOD_US);
	finish();
}

/* A booking whose channel went away is an orphan, not a lost slot. */
ZTEST(radiant_sched, test_d2_an_orphan_booking_is_counted_apart_from_a_late_slot)
{
	struct radiant_sched_rx sr;
	radiant_time_t t0;

	fake_radio_caps_mut()->min_arm_lead_us = (uint16_t)SHAPE_LEAD_MPSL;
	fake_radio_caps_mut()->min_arm_lead_in_grant_us = 200u;
	fake_radio_caps_mut()->max_window_us = SHAPE_MAXWIN_MPSL;
	fake_radio_caps_mut()->booking = true;
	fake_radio_caps_mut()->min_arm_lead_elastic_us = SHAPE_EL_LEAD_D2;
	bring_up();

	t0 = radiant_radio_now() + 3u * SHAPE_PERIOD_US;
	rx_req_init(&sr, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), search_filter, 8u,
		    t0 - 2u * SHAPE_PERIOD_US, RADIANT_TIME_NEVER);
	sr.chunk_us = 260000u;
	zassert_ok(radiant_sched_request_rx(SHAPE_SCAN_CH, &sr));
	post_track(0u, t0, t0 + (radiant_time_t)SHAPE_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	fake_radio_advance_to(t0 - 30000u);
	zassert_true(fake_radio_book_stats()->placed >= 1u);

	zassert_ok(radiant_sched_cancel(0u));
	fake_radio_advance_to(t0 - BOOK_DUE_BEFORE_OPEN_US);
	fake_radio_fire_book_due();

	zassert_equal(1u, radiant_sched_stats_get()->book_orphan, NULL);
	zassert_equal(0u, radiant_sched_stats_get()->book_late, NULL);
	zassert_equal(0u, radiant_sched_stats_get()->book_saved, NULL);
	zassert_ok(radiant_sched_cancel(SHAPE_SCAN_CH));
	finish();
}

/*
 * The owner's thread sleeps on a booked request's stale bound, trusting
 * book_due to arm it (radiant_sched_recheck_at()). A book_due whose pass is
 * refused (EBUSY) keeps the request with no done callback, so nothing would
 * wake the thread for about ARMED_STALE_US: the pass rings the wakeup, and
 * the overdue booking makes recheck_at() answer 0 (the thread's tick).
 */
ZTEST(radiant_sched, test_d2_a_booking_refused_at_its_due_rings_the_owner)
{
	radiant_time_t t0;
	uint32_t       wakes;

	fake_radio_caps_mut()->min_arm_lead_us = (uint16_t)SHAPE_LEAD_MPSL;
	fake_radio_caps_mut()->min_arm_lead_in_grant_us = 200u;
	fake_radio_caps_mut()->max_window_us = SHAPE_MAXWIN_MPSL;
	fake_radio_caps_mut()->booking = true;
	fake_radio_caps_mut()->min_arm_lead_elastic_us = SHAPE_EL_LEAD_D2;
	bring_up();

	/* The first arm is refused: booked, kept, nothing armed. */
	t0 = radiant_radio_now() + 3u * SHAPE_PERIOD_US;
	fake_radio_force_next_arm(RADIANT_RADIO_EBUSY);
	post_track(0u, t0, t0 + (radiant_time_t)SHAPE_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	TC_PRINT("d2-refused-due: placed=%u recheck=%llu t0=%llu\n",
		 fake_radio_book_stats()->placed,
		 (unsigned long long)radiant_sched_recheck_at(),
		 (unsigned long long)t0);
	zassert_true(fake_radio_book_stats()->placed >= 1u, "setup: not booked");
	zassert_true(radiant_sched_pending(0u), "setup: not kept");
	zassert_true(radiant_sched_recheck_at() > t0,
		     "setup: a future booking did not leave the owner a deadline");

	/* book_due, refused again. */
	fake_radio_advance_to(t0 - BOOK_DUE_BEFORE_OPEN_US);
	wakes = test_event_wakeups();
	fake_radio_force_next_arm(RADIANT_RADIO_EBUSY);
	fake_radio_fire_book_due();
	zassert_equal(1u, radiant_sched_stats_get()->book_late, NULL);
	zassert_true(radiant_sched_pending(0u), "the refused request was dropped");
	zassert_true(test_event_wakeups() > wakes,
		     "a refused book_due rang nothing: the owner sleeps on");
	zassert_equal(0u, radiant_sched_recheck_at(),
		      "an overdue booking left the owner on its stale bound");

	/* The tick that answer asks for arms it. */
	zassert_ok(radiant_sched_tick());
	zassert_not_equal(0u, radiant_sched_recheck_at(), "the tick did not arm it");
	fake_radio_advance_to(t0 + SHAPE_PERIOD_US / 2u);
	zassert_equal(0u, log.missed_count[0], "the slot was lost");
	finish();
}

/*
 * Three tracked operations inside one lead. Two sessions fix a pair; a third
 * has nowhere to book until one frees. A characterization, not a target: it
 * records which slots are kept, and says so loudly if that changes.
 */
ZTEST(radiant_sched, test_d2_three_tracked_operations_inside_one_lead)
{
	static const struct { uint32_t gap_us; } cases[] = {{1000u}, {5000u}, {8000u}, {12000u}};

	for (size_t i = 0u; i < ARRAY_SIZE(cases); i++) {
		const uint32_t periods = 12u;
		radiant_time_t t0;
		uint32_t arms_ok;

		sched_before(NULL);
		fake_radio_caps_mut()->min_arm_lead_us = (uint16_t)SHAPE_LEAD_MPSL;
		fake_radio_caps_mut()->min_arm_lead_in_grant_us = 200u;
		fake_radio_caps_mut()->max_window_us = SHAPE_MAXWIN_MPSL;
		fake_radio_caps_mut()->booking = true;
		fake_radio_caps_mut()->min_arm_lead_elastic_us = SHAPE_EL_LEAD_D2;
		bring_up();

		t0 = radiant_radio_now() + 3u * SHAPE_PERIOD_US;
		log.repost = true;
		log.repost_period_us = SHAPE_PERIOD_US;
		log.repost_window_us = SHAPE_WINDOW_US;
		log.repost_mask = 0x7u;
		for (uint8_t ch = 0u; ch < 3u; ch++) {
			log.next_open[ch] = t0 + (radiant_time_t)ch * cases[i].gap_us;
			post_track(ch, log.next_open[ch],
				   log.next_open[ch] + (radiant_time_t)SHAPE_WINDOW_US);
		}
		zassert_ok(radiant_sched_tick());
		for (uint32_t k = 0u; k < periods; k++) {
			fake_radio_advance_to(t0 + (radiant_time_t)(k + 1u) * SHAPE_PERIOD_US);
		}
		arms_ok = log.ok_count[0] + log.ok_count[1] + log.ok_count[2];
		TC_PRINT("d2-three gap=%u us: ok=%u/%u/%u missed=%u/%u/%u denied=%u/%u/%u "
			 "booked=%u busy=%u\n", cases[i].gap_us, log.ok_count[0],
			 log.ok_count[1], log.ok_count[2], log.missed_count[0],
			 log.missed_count[1], log.missed_count[2], log.denied_count[0],
			 log.denied_count[1], log.denied_count[2],
			 radiant_sched_stats_get()->booked,
			 radiant_sched_stats_get()->book_busy);
		/* Every period serves at least the two the sessions can hold. */
		zassert_true(arms_ok >= 2u * (periods - 1u),
			     "gap %u served %u", cases[i].gap_us, arms_ok);
		log.repost = false;
		fake_radio_advance_to(radiant_radio_now() + 2u * SHAPE_PERIOD_US);
		finish();
	}
}

/* ---------------------------------------------------------------------------
 * ADR 0021 decision 5: the scan tail. A booking made while a scan runs asks for
 * a dithered stretch past its follow-on, and the chunk after the tracked
 * window is armed into that air at the in-grant lead instead of waiting out a
 * fresh request.
 * ---------------------------------------------------------------------------
 */
#define SHAPE_TAIL_US 10000u

ZTEST(radiant_sched, test_d2_tail_arms_the_scan_inside_the_booked_air)
{
	struct deaf_shape d;
	const struct fake_radio_book_stats *bs;

	shape_el_lead = SHAPE_EL_LEAD_D2;
	shape_tail = SHAPE_TAIL_US;
	measure_deaf_shape(1u, SHAPE_LEAD_MPSL, 200u, SHAPE_MAXWIN_MPSL, &d);
	bs = fake_radio_book_stats();
	shape_el_lead = 0u;
	shape_tail = 0u;
	report_shape("tail", 1u, &d);
	TC_PRINT("tail: arms=%u hits=%u overlaps=%u layout_b=%u fo=%u..%u missed=%u\n",
		 bs->tail_arms, bs->hits, bs->overlaps, bs->layout_b, bs->fo_min,
		 bs->fo_max, log.missed_count[0]);
	zassert_true(bs->tail_arms + 2u >= bs->hits, "tail %u of %u", bs->tail_arms, bs->hits);
	zassert_true(radiant_sched_stats_get()->scan_tail + 2u >= bs->hits, NULL);
	zassert_equal(0u, log.missed_count[0]);
	zassert_equal(0u, log.denied_count[0], NULL);
	zassert_equal(0u, bs->layout_b, NULL);
	zassert_equal(0u, bs->overlaps, NULL);
}

/* The band after the slot is the one the tail exists to close, and the gap it
 * leaves moves period to period because the tail is dithered. */
ZTEST(radiant_sched, test_d2_tail_closes_the_band_after_the_slot)
{
	struct deaf_shape plain;
	struct deaf_shape tail;

	shape_el_lead = SHAPE_EL_LEAD_D2;
	measure_deaf_shape(1u, SHAPE_LEAD_MPSL, 200u, SHAPE_MAXWIN_MPSL, &plain);
	sched_before(NULL);
	shape_tail = SHAPE_TAIL_US;
	measure_deaf_shape(1u, SHAPE_LEAD_MPSL, 200u, SHAPE_MAXWIN_MPSL, &tail);
	shape_tail = 0u;
	shape_el_lead = 0u;
	report_shape("plain", 1u, &plain);
	report_shape("tail", 1u, &tail);
	zassert_true(tail.deaf_us + 3000u <= plain.deaf_us,
		     "deaf %u vs %u", tail.deaf_us, plain.deaf_us);
	zassert_true(tail.longest_gap_us <= plain.longest_gap_us, NULL);
}

/* The tail must never reach another committed operation's booking: the arbiter
 * would refuse the later one, first come first served. */
ZTEST(radiant_sched, test_d2_tail_keeps_an_r1_pair)
{
	static const uint32_t offsets[] = {5000u, 12000u, 24000u};

	for (size_t i = 0u; i < ARRAY_SIZE(offsets); i++) {
		struct r1_result r;

		sched_before(NULL);
		shape_el_lead = SHAPE_EL_LEAD_D2;
		shape_tail = 20000u;
		r1_with_scan = true;
		r1_measure(offsets[i], &r);
		TC_PRINT("tail-r1 offset=%u: ch0 ok=%u missed=%u ch1 ok=%u missed=%u "
			 "overlaps=%u\n", offsets[i], r.ok[0], r.missed[0], r.ok[1],
			 r.missed[1], fake_radio_book_stats()->overlaps);
		shape_el_lead = 0u;
		shape_tail = 0u;
		r1_with_scan = false;
		zassert_equal(0u, r.missed[0] + r.missed[1], "offset %u", offsets[i]);
		zassert_equal(0u, fake_radio_book_stats()->overlaps, "offset %u", offsets[i]);
		zassert_true(r.ok[0] >= 11u && r.ok[1] >= 11u, "ok %u/%u", r.ok[0],
			     r.ok[1]);
	}
}

/* With no scan running there is nothing to arm into a tail, so no air is
 * asked for. And with one, the dither stays inside its band. */
ZTEST(radiant_sched, test_d2_tail_is_only_asked_for_while_a_scan_runs)
{
	struct r1_result r;
	struct deaf_shape d;
	const struct fake_radio_book_stats *bs;

	shape_el_lead = SHAPE_EL_LEAD_D2;
	shape_tail = SHAPE_TAIL_US;
	r1_measure(120000u, &r);
	zassert_equal(0u, fake_radio_book_stats()->fo_max,
		      "fo_max %u", fake_radio_book_stats()->fo_max);
	zassert_equal(0u, fake_radio_book_stats()->tail_arms, NULL);

	sched_before(NULL);
	measure_deaf_shape(1u, SHAPE_LEAD_MPSL, 200u, SHAPE_MAXWIN_MPSL, &d);
	bs = fake_radio_book_stats();
	shape_el_lead = 0u;
	shape_tail = 0u;
	zassert_true(bs->fo_max < (SHAPE_TAIL_US * 3u) / 2u, "fo_max %u", bs->fo_max);
	zassert_true(bs->fo_max > SHAPE_TAIL_US, "fo_max %u", bs->fo_max);
}

/* A window a burst may follow (burst_tail_us, the Equipment Component
 * controller's channel) asks for that air in every booking with no scan
 * running, where the scan tail asks for none: the only air an MPSL grant
 * beside an 802.15.4 receiver gives a burst's later packets, since every
 * extension is refused there (bench 2026-12-20, D2XT ok=0 of 324). */
ZTEST(radiant_sched, test_d2_burst_tail_is_asked_for_without_a_scan)
{
	struct r1_result r;

	shape_el_lead = SHAPE_EL_LEAD_D2;
	log.burst_tail_us[0] = 10530u;
	r1_measure(120000u, &r);
	shape_el_lead = 0u;
	zassert_equal(10530u, fake_radio_book_stats()->fo_max,
		      "fo_max %u", fake_radio_book_stats()->fo_max);
	zassert_true(radiant_sched_stats_get()->burst_tail >= 10u, "%u",
		     radiant_sched_stats_get()->burst_tail);
	zassert_equal(0u, r.missed[0] + r.missed[1], NULL);
	zassert_true(r.ok[0] >= 11u && r.ok[1] >= 11u, "ok %u/%u", r.ok[0], r.ok[1]);
}

/* Unlike the scan tail, a burst's air that reaches another committed operation
 * takes it in: the neighbour 5 ms behind keeps every slot no burst uses. */
ZTEST(radiant_sched, test_d2_burst_tail_takes_a_neighbour_in)
{
	struct r1_result r;

	shape_el_lead = SHAPE_EL_LEAD_D2;
	log.burst_tail_us[0] = 10530u;
	r1_measure(5000u, &r);
	shape_el_lead = 0u;
	zassert_true(fake_radio_book_stats()->fo_max >= 10530u,
		     "fo_max %u", fake_radio_book_stats()->fo_max);
	zassert_equal(0u, r.missed[1], "the neighbour lost %u", r.missed[1]);
	zassert_true(r.ok[1] >= 11u, "ok %u", r.ok[1]);
}

/*
 * The transmit that starts a slave's burst takes its channel's slot from the
 * tracked window that books the burst's air (struct radiant_sched_tx::
 * burst_tail_us). In that window's live booking it is armed into it and asks
 * for nothing more; booked on its own it asks for the air itself, or packet
 * 1 has none beside Thread (bench 2026-12-21: packet 1 MISSED with the radio
 * idle in 164 of 206 losses on the fan's channel).
 */
ZTEST(radiant_sched, test_d2_a_burst_transmit_books_its_own_air_only_alone)
{
	struct radiant_sched_tx t;
	radiant_time_t          t0;
	uint32_t                asked;

	fake_radio_caps_mut()->booking = true;
	bring_up();
	t0 = radiant_radio_now() + 40000u;
	log.follow_on_us[0] = 4150u;
	log.burst_tail_us[0] = 10530u;
	post_track(0u, t0, t0 + 500u);
	zassert_ok(radiant_sched_tick());
	asked = radiant_sched_stats_get()->burst_tail;
	zassert_equal(1u, asked, "setup: the window booked no burst air");

	/* Packet 0 in the window's reply slot: in its booking. */
	tx_req_init(&t, 0u, t0 + RADIANT_TRANSFER_SLOT_REPLY_US);
	t.follow_on_us = 1960u;
	t.burst_tail_us = 10530u;
	zassert_ok(radiant_sched_request_tx(0u, &t));
	zassert_ok(radiant_sched_tick());
	zassert_equal(asked, radiant_sched_stats_get()->burst_tail,
		      "a transmit in its window's booking asked for more air");

	/* Packet 0 with no window booked before it: it asks itself, once the
	 * operation armed in front of it is over (its booking can wait). */
	/* (a follow-on longer than the window's, so its booking is the
	 * longest any asked for) */
	tx_req_init(&t, 1u, t0 + 30000u);
	t.follow_on_us = 5000u;
	t.burst_tail_us = 10530u;
	zassert_ok(radiant_sched_request_tx(1u, &t));
	zassert_ok(radiant_sched_tick());
	fake_radio_advance_past_tx(t0 + RADIANT_TRANSFER_SLOT_REPLY_US);
	zassert_equal(asked + 1u, radiant_sched_stats_get()->burst_tail,
		      "a burst's transmit booked alone asked for no burst air");
	zassert_equal(5000u + 10530u, fake_radio_book_stats()->fo_max, "fo_max %u",
		      fake_radio_book_stats()->fo_max);
	finish();
}

/*
 * A neighbour about to run, and over before the burst, does not keep the
 * burst's air back. Bookings are made about a lead ahead (book_can_wait()), so
 * a neighbour is often near now when a burst's slot is booked, and the check
 * for one that is back a period later took it for one beside the burst. Both a
 * tracked window and the transmit that starts a burst, 25 ms after it.
 */
ZTEST(radiant_sched, test_d2_a_neighbour_over_before_the_burst_leaves_its_air)
{
	for (uint32_t tx = 0u; tx < 2u; tx++) {
		const uint32_t fo = (tx != 0u) ? 1960u : 4150u;
		radiant_time_t t0;

		sched_before(NULL);
		fake_radio_caps_mut()->min_arm_lead_us = (uint16_t)SHAPE_LEAD_MPSL;
		fake_radio_caps_mut()->min_arm_lead_in_grant_us = 200u;
		fake_radio_caps_mut()->max_window_us = SHAPE_MAXWIN_MPSL;
		fake_radio_caps_mut()->booking = true;
		fake_radio_book_arbiter(250u, 1400u);
		bring_up();
		t0 = radiant_radio_now() + 40000u;
		log.follow_on_us[0] = 4150u;
		log.follow_on_us[1] = 4150u;
		log.burst_tail_us[0] = 10530u;

		/* The neighbour, 2 ms before it opens. */
		post_track(1u, t0, t0 + 500u);
		zassert_ok(radiant_sched_tick());
		fake_radio_advance_to(t0 - 2000u);
		zassert_equal(0u, radiant_sched_stats_get()->burst_tail);

		if (tx != 0u) {
			struct radiant_sched_tx t;

			tx_req_init(&t, 0u, t0 + 25000u);
			t.follow_on_us = 1960u;
			t.burst_tail_us = 10530u;
			zassert_ok(radiant_sched_request_tx(0u, &t));
		} else {
			post_track(0u, t0 + 25000u, t0 + 25500u);
		}
		zassert_ok(radiant_sched_tick());
		zassert_equal(1u, radiant_sched_stats_get()->burst_tail,
			      "tx %u: no burst air beside a neighbour that is over", tx);
		zassert_equal(fo + 10530u, fake_radio_book_stats()->fo_max, "tx %u: %u",
			      tx, fake_radio_book_stats()->fo_max);

		/* Neither loses its slot to the other's air. (The fake arms no
		 * transmit from its booking, so that one stops at the request.) */
		if (tx != 0u) {
			zassert_ok(radiant_sched_cancel(0u));
		}
		fake_radio_advance_to(t0 + 60000u);
		zassert_equal(0u, fake_radio_book_stats()->overlaps, "tx %u", tx);
		for (uint8_t ch = 0u; ch < 2u; ch++) {
			zassert_equal(0u, log.missed_count[ch] + log.denied_count[ch],
				      "tx %u: channel %u", tx, ch);
		}
		finish();
	}
}

/*
 * A burst that shares a booking with a neighbour has its air (bench 2026-12-22,
 * a treadmill 1.9 to 2.2 ms after an aero panel: every burst on their shared
 * slots ended after packet 0 or 1). Three layouts, channel 0 the burst's:
 *   0: packet 0 lies in the air of the neighbour's window, which opens first;
 *   1: channel 0's own window opens first and takes the neighbour in;
 *   2: as 1, with a third operation inside the burst's air: taken in too.
 */
ZTEST(radiant_sched, test_d2_a_burst_sharing_a_booking_has_its_air)
{
	static const uint32_t fo_want[] = {
		250u + 1960u + 10530u - 200u, 4150u + 10530u,
		12200u + 4150u + 300u - 200u,
	};

	for (uint32_t k = 0u; k < ARRAY_SIZE(fo_want); k++) {
		radiant_time_t t0;

		sched_before(NULL);
		fake_radio_caps_mut()->min_arm_lead_us = (uint16_t)SHAPE_LEAD_MPSL;
		fake_radio_caps_mut()->min_arm_lead_in_grant_us = 200u;
		fake_radio_caps_mut()->max_window_us = SHAPE_MAXWIN_MPSL;
		fake_radio_caps_mut()->booking = true;
		fake_radio_book_arbiter(250u, 1400u);
		bring_up();
		t0 = radiant_radio_now() + 40000u;
		for (uint8_t ch = 0u; ch < 3u; ch++) {
			log.follow_on_us[ch] = 4150u;
		}
		log.burst_tail_us[0] = 10530u;
		if (k == 0u) {
			struct radiant_sched_tx t;
			struct radiant_sched_rx sr;

			/* A sweep: with one, the window is booked, not the
			 * transmit that will run in its air. */
			fake_radio_caps_mut()->min_arm_lead_elastic_us = SHAPE_EL_LEAD_D2;
			rx_req_init(&sr, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH),
				    search_filter, 8u, t0 - 40000u, RADIANT_TIME_NEVER);
			sr.chunk_us = 10000u;
			zassert_ok(radiant_sched_request_rx(SHAPE_SCAN_CH, &sr));
			tx_req_init(&t, 0u, t0 + 250u);
			t.follow_on_us = 1960u;
			t.burst_tail_us = 10530u;
			zassert_ok(radiant_sched_request_tx(0u, &t));
			post_track(1u, t0, t0 + 200u);
		} else {
			post_track(0u, t0, t0 + 200u);
			post_track(1u, t0 + 2000u, t0 + 2200u);
		}
		if (k == 2u) {
			post_track(2u, t0 + 12000u, t0 + 12200u);
		}
		zassert_ok(radiant_sched_tick());
		zassert_equal(fo_want[k], fake_radio_book_stats()->fo_max, "layout %u: %u", k,
			      fake_radio_book_stats()->fo_max);
		zassert_equal(1u, radiant_sched_stats_get()->burst_tail, "layout %u", k);
		if (k == 0u) {
			zassert_ok(radiant_sched_cancel(SHAPE_SCAN_CH));
			zassert_ok(radiant_sched_cancel(0u));
		}
		fake_radio_advance_to(t0 + 60000u);
		zassert_equal(0u, fake_radio_book_stats()->overlaps, "layout %u", k);
		for (uint8_t ch = 0u; ch < 3u; ch++) {
			zassert_equal(0u, log.missed_count[ch] + log.denied_count[ch],
				      "layout %u: channel %u", k, ch);
		}
		finish();
	}
}

/*
 * A NEIGHBOUR'S WINDOW JUST BEFORE A BURST (bench 2026-12-22, pairing a tire
 * beside another of the same period: "near=7-3498us", at every attempt). The
 * transmit was armed first whenever the window ended less than one arm lead
 * before it: the window's slot was lost, and as it was still pending the
 * transmit's booking left the burst's air out, so packet 1 was MISSED too. The
 * window books first now; both have their air, in one booking or in two.
 */
ZTEST(radiant_sched, test_d2_a_window_before_a_burst_costs_neither)
{
	static const uint32_t gaps[] = {3498u, 5500u, 9000u, 14000u, 22000u};

	for (size_t i = 0u; i < ARRAY_SIZE(gaps); i++) {
		struct radiant_sched_tx t;
		radiant_time_t          t0;

		sched_before(NULL);
		fake_radio_caps_mut()->min_arm_lead_us = (uint16_t)SHAPE_LEAD_MPSL;
		fake_radio_caps_mut()->min_arm_lead_in_grant_us = 200u;
		fake_radio_caps_mut()->max_window_us = SHAPE_MAXWIN_MPSL;
		fake_radio_caps_mut()->booking = true;
		fake_radio_book_arbiter(250u, 1400u);
		bring_up();
		t0 = radiant_radio_now() + 60000u;
		log.follow_on_us[1] = 4150u;
		tx_req_init(&t, 0u, t0 + gaps[i]);
		t.follow_on_us = 1960u;
		t.burst_tail_us = 10530u;
		zassert_ok(radiant_sched_request_tx(0u, &t));
		post_track(1u, t0, t0 + 200u);
		zassert_ok(radiant_sched_tick());
		zassert_equal(1u, radiant_sched_stats_get()->burst_tail,
			      "+%u us: the burst asked for no air", gaps[i]);
		zassert_true(fake_radio_book_stats()->fo_max >= 1960u + 10530u, "+%u us: %u",
			     gaps[i], fake_radio_book_stats()->fo_max);

		/* (The fake arms no transmit from its booking.) */
		zassert_ok(radiant_sched_cancel(0u));
		fake_radio_advance_to(t0 + 60000u);
		zassert_equal(0u, log.missed_count[1] + log.denied_count[1] +
					  log.aborted_count[1],
			      "+%u us: the window lost its slot", gaps[i]);
		zassert_equal(0u, fake_radio_book_stats()->overlaps, "+%u us", gaps[i]);
		finish();
	}
}

/*
 * A NEIGHBOUR INSIDE A BURST'S AIR is taken into the booking, as one that
 * follows the window closely is, and the burst's air stays. It was left out
 * before, at every phase from one join gap to the end of that air. No burst
 * runs here, so the neighbour loses no slot.
 */
ZTEST(radiant_sched, test_d2_a_neighbour_in_a_bursts_air_is_taken_in)
{
	static const uint32_t gaps[] = {5000u, 8000u, 11000u, 14000u, 17000u};

	for (size_t i = 0u; i < ARRAY_SIZE(gaps); i++) {
		radiant_time_t t0;

		sched_before(NULL);
		fake_radio_caps_mut()->min_arm_lead_us = (uint16_t)SHAPE_LEAD_MPSL;
		fake_radio_caps_mut()->min_arm_lead_in_grant_us = 200u;
		fake_radio_caps_mut()->max_window_us = SHAPE_MAXWIN_MPSL;
		fake_radio_caps_mut()->booking = true;
		fake_radio_book_arbiter(250u, 1400u);
		bring_up();
		t0 = radiant_radio_now() + 60000u;
		log.follow_on_us[0] = 4150u;
		log.follow_on_us[1] = 4150u;
		log.burst_tail_us[0] = 10530u;
		post_track(0u, t0, t0 + 200u);
		post_track(1u, t0 + gaps[i], t0 + gaps[i] + 200u);
		zassert_ok(radiant_sched_tick());
		zassert_equal(1u, radiant_sched_stats_get()->burst_tail,
			      "+%u us: the burst asked for no air", gaps[i]);
		zassert_true(fake_radio_book_stats()->fo_max >= 4150u + 10530u, "+%u us: %u",
			     gaps[i], fake_radio_book_stats()->fo_max);
		fake_radio_advance_to(t0 + 60000u);
		for (uint8_t ch = 0u; ch < 2u; ch++) {
			zassert_equal(0u, log.missed_count[ch] + log.denied_count[ch] +
						  log.aborted_count[ch],
				      "+%u us: channel %u", gaps[i], ch);
		}
		zassert_equal(0u, fake_radio_book_stats()->overlaps, "+%u us", gaps[i]);
		finish();
	}
}

#if defined(CONFIG_RADIANT_SCHED_DIAG)
/*
 * No neighbour keeps a component's window from asking for its burst's air
 * (bench B3/B5 of 2026-12-20, owner ruling 82): channel 1 at every phase of the
 * period, 2.5 ms apart, no scan, the MPSL gate's leads. While tail_clear()
 * decided, about a quarter of the phases of ONE 4 Hz neighbour left every burst
 * without air for packet 1.
 */
ZTEST(radiant_sched, test_diag_burst_air_by_neighbour_phase)
{
	uint32_t no_air_us = 0u;
	uint32_t own_lost = 0u;
	uint32_t other_lost = 0u;
	uint32_t near = 0u;

	for (uint32_t off = 2500u; off < SHAPE_PERIOD_US; off += 2500u) {
		struct r1_result               r;
		struct radiant_sched_diag_chan d;

		sched_before(NULL);
		shape_el_lead = SHAPE_EL_LEAD_D2;
		log.follow_on_us[0] = 4150u;
		log.follow_on_us[1] = 4150u;
		log.burst_tail_us[0] = 10530u;
		fake_radio_book_arbiter(250u, 1000u);
		r1_measure(off, &r);
		shape_el_lead = 0u;
		(void)radiant_sched_diag_take(0u, &d);
		own_lost += r.missed[0] + log.denied_count[0];
		other_lost += r.missed[1] + log.denied_count[1];
		if (d.air_booked[RADIANT_SCHED_DIAG_AIR_FULL] <
		    d.air_booked[RADIANT_SCHED_DIAG_AIR_NEAR] +
			    d.air_booked[RADIANT_SCHED_DIAG_AIR_JOIN]) {
			no_air_us += 2500u;
			TC_PRINT("burst air: none at +%u us (full %u near %u join %u)\n",
				 off, d.air_booked[RADIANT_SCHED_DIAG_AIR_FULL],
				 d.air_booked[RADIANT_SCHED_DIAG_AIR_NEAR],
				 d.air_booked[RADIANT_SCHED_DIAG_AIR_JOIN]);
		}
		near += d.air_booked[RADIANT_SCHED_DIAG_AIR_NEAR];
	}
	TC_PRINT("burst air: none in %u of %u us of phase; lost own %u other %u\n",
		 no_air_us, SHAPE_PERIOD_US, own_lost, other_lost);
	zassert_equal(0u, near, "a neighbour kept the air back %u times", near);
	zassert_equal(0u, no_air_us, "%u us", no_air_us);
}
#endif

/*
 * THREE TRACKED CHANNELS LATCH ONE OUT (bench B3/B6, 2026-12-22: a component
 * heard twice in 28 s while it transmitted). Two components at 125 ms, their
 * phases locked `off` apart, and a heart-rate strap at 246 ms drifting through
 * them, a sweep behind, the MPSL gate's leads and its strict arbiter.
 *
 * Once the strap has cost the later component one slot (three windows, two
 * sessions), ADR 0024's loser turn makes that component the leader. Its window
 * then merges the earlier component's, 15 ms wide, and that union lies in
 * neither of the two bookings just made for the two windows, so it is a fresh
 * request over our own booked air and is refused. The refusal does not clear
 * s.lost_mask, so the next slot goes the same way, for as long as the phases
 * hold. Sixteen in a row is a search (RADIANT_CHANNEL_DENY_TO_SEARCH), and the
 * channel is found again at the same phase.
 *
 * Returns the longest run of windows either component lost. Stops while the
 * later one is `stop_at` into a run (0 = runs 20 s).
 */
static uint32_t latch_burst; /* components ask for a burst's air */

static uint32_t latch_measure(uint32_t off_us, uint32_t stop_at)
{
	const radiant_time_t t0 = 1000000u;
	radiant_time_t       base;
	uint32_t             worst;

	sched_before(NULL);
	fake_radio_caps_mut()->min_arm_lead_us = (uint16_t)SHAPE_LEAD_MPSL;
	fake_radio_caps_mut()->min_arm_lead_in_grant_us = 200u;
	fake_radio_caps_mut()->max_window_us = SHAPE_MAXWIN_MPSL;
	fake_radio_caps_mut()->booking = true;
	fake_radio_caps_mut()->min_arm_lead_elastic_us = SHAPE_EL_LEAD_CONTENDED;
	fake_radio_book_arbiter(250u, 1400u);
	bring_up();
	base = radiant_radio_now() + t0;
	{
		struct radiant_sched_rx sr;

		rx_req_init(&sr, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH),
			    search_filter, 8u, base - 500000u, RADIANT_TIME_NEVER);
		sr.chunk_us = 260000u;
		zassert_ok(radiant_sched_request_rx(SHAPE_SCAN_CH, &sr));
	}
	log.repost = true;
	log.repost_mask = 0x7u;
	log.repost_window_us = SHAPE_WINDOW_US;
	log.period_us[0] = SHAPE_PERIOD_US;
	log.period_us[1] = 125000u;
	log.period_us[2] = 125000u;
	log.next_open[0] = base;
	log.next_open[1] = base + 40000u;
	log.next_open[2] = base + 40000u + off_us;
	for (uint8_t ch = 0u; ch < 3u; ch++) {
		log.follow_on_us[ch] = 4150u;
		log.burst_tail_us[ch] = (ch != 0u) ? latch_burst : 0u;
		post_track(ch, log.next_open[ch],
			   log.next_open[ch] + (radiant_time_t)SHAPE_WINDOW_US);
	}
	zassert_ok(radiant_sched_tick());
	for (uint32_t k = 1u; k <= 200u; k++) {
		fake_radio_advance_to(base + (radiant_time_t)k * 100000u);
		if (stop_at != 0u && log.lost_run[2] >= stop_at) {
			break;
		}
	}
	worst = MAX(log.lost_run_max[1], log.lost_run_max[2]);
	return worst;
}

static void latch_end(void)
{
	log.repost = false;
	zassert_ok(radiant_sched_cancel(SHAPE_SCAN_CH));
	fake_radio_advance_to(radiant_radio_now() + 2u * SHAPE_PERIOD_US);
	/* Not finish(): twenty seconds overrun the fake's arm and event logs,
	 * which it reports as a violation. Any other one still fails. */
	for (uint32_t i = 0u; i < MIN(fake_radio_viol_count(), 8u); i++) {
		zassert_equal(FAKE_RADIO_VIOL_LOG_FULL, fake_radio_viol(i)->code, "%s",
			      fake_radio_viol_name(fake_radio_viol(i)->code));
	}
	sched_before(NULL);
}

ZTEST(radiant_sched, test_three_tracked_channels_latch_none_out)
{
	uint32_t bad = 0u;
	uint32_t worst = 0u;
	uint32_t served[3] = {0u, 0u, 0u};
	uint32_t full = 0u;
	uint32_t none = 0u;

	for (uint32_t i = 0u; i < 100u; i++) {
		const uint32_t off = (i % 50u) * 2500u;
		uint32_t       run;

		latch_burst = (i >= 50u) ? 10530u : 0u;
		if (i == 50u) {
			TC_PRINT("latch: no burst air: %u bad, worst %u; served %u %u %u\n",
				 bad, worst, served[0], served[1], served[2]);
			worst = 0u;
			memset(served, 0, sizeof(served));
		}
		run = latch_measure(off, 0u);

		if (run >= 16u) {
			bad++;
			TC_PRINT("latch: +%u us, %u in a row (served %u of 81, %u of 160, %u of 160)\n",
				 off, run, log.ok_count[0], log.ok_count[1],
				 log.ok_count[2]);
		}
		worst = MAX(worst, run);
		served[0] += log.ok_count[0];
		served[1] += log.ok_count[1];
		served[2] += log.ok_count[2];
#if defined(CONFIG_RADIANT_SCHED_DIAG)
		for (uint8_t c = 1u; c < 3u; c++) {
			struct radiant_sched_diag_chan d;

			if (radiant_sched_diag_take(c, &d)) {
				full += d.air_booked[RADIANT_SCHED_DIAG_AIR_FULL];
				none += d.air_booked[RADIANT_SCHED_DIAG_AIR_NEAR] +
					d.air_booked[RADIANT_SCHED_DIAG_AIR_JOIN];
			}
		}
#endif
		latch_end();
	}
	TC_PRINT("latch: %u of 50 phases lose 16 in a row, worst %u; served %u %u %u\n",
		 bad, worst, served[0], served[1], served[2]);
	TC_PRINT("latch: bookings with a burst's air %u, without %u\n", full, none);
	latch_burst = 0u;
	zassert_equal(0u, bad);
}

/*
 * THE SWEEP STARVED BY OUR OWN BOOKINGS (bench 2026-12-22, abs10). The bench's
 * channels at their real periods: a light (4084 counts), an FE-C (8192) and a
 * strength component (4096, asking for a burst's air), with the shared sweep
 * for two devices that are never found. FE-C and strength hold one phase for
 * the run (`fe_off`), the light drifts through both in 42 s. The gate's leads,
 * strict arbiter and scan tail, its 10 ms chunk while MPSL refuses extensions,
 * a slot for every chunk, the 2 ms due timer, and the event thread's tick after
 * each completion and every 50 ms.
 */
struct starve_result {
	uint32_t refused;      /* chunks refused, no slot free */
	uint32_t worst_5s;     /* most in 5 s */
	uint32_t tail_arms;
	uint32_t listen_pm;    /* sweep's air, per mille */
	uint32_t ok[3];
	uint32_t lost[3];
	uint32_t run_max;
	uint32_t spared;       /* bookings put off */
};

#define STARVE_STEP_US 500u
#define STARVE_S       45u

static void starve_measure(uint32_t fe_off, uint32_t tracked, bool scan,
			   struct starve_result *r)
{
	static const uint16_t counts[3] = {4084u, 8192u, 4096u};
	const uint32_t offs[3] = {60000u, 0u, fe_off};
	radiant_time_t base;
	uint32_t       last = 0u;
	uint32_t       n_done;
	bool           tick = true;

	memset(r, 0, sizeof(*r));
	sched_before(NULL);
	fake_radio_caps_mut()->min_arm_lead_us = (uint16_t)SHAPE_LEAD_MPSL;
	fake_radio_caps_mut()->min_arm_lead_in_grant_us = 200u;
	fake_radio_caps_mut()->max_window_us = SHAPE_MAXWIN_MPSL;
	fake_radio_caps_mut()->booking = true;
	fake_radio_caps_mut()->min_arm_lead_elastic_us = SHAPE_EL_LEAD_CONTENDED;
	fake_radio_caps_mut()->scan_tail_us = SHAPE_TAIL_US;
	fake_radio_book_arbiter(250u, 1400u);
	fake_radio_book_count_chunks(true);
	bring_up();
	base = radiant_radio_now() + 1000000u;
	if (scan) {
		struct radiant_sched_rx sr;

		rx_req_init(&sr, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH),
			    search_filter, 8u, base - 500000u, RADIANT_TIME_NEVER);
		sr.chunk_us = 10000u;
		zassert_ok(radiant_sched_request_rx(SHAPE_SCAN_CH, &sr));
	}
	log.repost = true;
	log.repost_mask = tracked;
	log.repost_window_us = SHAPE_WINDOW_US;
	for (uint8_t ch = 0u; ch < 3u; ch++) {
		if ((tracked & (1u << ch)) == 0u) {
			continue;
		}
		log.period_us[ch] = (uint32_t)(((uint64_t)counts[ch] * 1000000u) / 32768u);
		log.next_open[ch] = base + offs[ch];
		log.follow_on_us[ch] = 4150u;
		log.burst_tail_us[ch] = (ch == 2u) ? 10530u : 0u;
		post_track(ch, log.next_open[ch],
			   log.next_open[ch] + (radiant_time_t)SHAPE_WINDOW_US);
	}
	n_done = 0u;
	for (uint32_t k = 0u; k < (STARVE_S * 1000000u) / STARVE_STEP_US; k++) {
		if (tick || (k % (50000u / STARVE_STEP_US)) == 0u) {
			tick = false;
			zassert_ok(radiant_sched_tick());
		}
		fake_radio_advance_to(base - 500000u +
				      (radiant_time_t)k * STARVE_STEP_US);
		if (fake_radio_book_due_within(2000u) && fake_radio_is_idle()) {
			fake_radio_fire_book_due();
		}
		/* A refused chunk's own done is not a new completion. */
		if (log.n_done - log.denied_count[SHAPE_SCAN_CH] != n_done) {
			n_done = log.n_done - log.denied_count[SHAPE_SCAN_CH];
			tick = true;
		}
		if ((k + 1u) % (5000000u / STARVE_STEP_US) == 0u) {
			const uint32_t d = fake_radio_book_stats()->chunk_no_session - last;

			last += d;
			r->worst_5s = MAX(r->worst_5s, d);
		}
	}
	r->refused = fake_radio_book_stats()->chunk_no_session;
	r->tail_arms = fake_radio_book_stats()->tail_arms;
	r->spared = radiant_sched_stats_get()->book_spared;
	r->listen_pm = (uint32_t)(log.scan_listen_us / (STARVE_S * 1000u));
	for (uint8_t ch = 0u; ch < 3u; ch++) {
		r->ok[ch] = log.ok_count[ch];
		r->lost[ch] = log.missed_count[ch] + log.denied_count[ch] +
			      log.aborted_count[ch];
		r->run_max = MAX(r->run_max, log.lost_run_max[ch]);
	}
	latch_end();
}

static void starve_print(uint32_t tracked, bool scan, uint32_t off,
			 const struct starve_result *r)
{
	TC_PRINT("starve tracked=%x sweep=%u fe+%u: refused %u (worst 5 s %u) spared %u "
		 "tail %u listen %u pm ok %u/%u/%u lost %u/%u/%u run %u\n",
		 tracked, scan, off, r->refused, r->worst_5s, r->spared, r->tail_arms,
		 r->listen_pm, r->ok[0], r->ok[1], r->ok[2], r->lost[0], r->lost[1],
		 r->lost[2], r->run_max);
}

/* No chunk refused for want of a session, and a sweep beside two or three
 * tracked channels keeps most of the 40 % it has beside one. When every
 * booking was made at once: about 150 refused in 5 s, and 8 to 24 % listened (bench: 114 refused, two
 * channels tracked, nothing but tails and bookings granted). */
ZTEST(radiant_sched, test_the_sweep_is_not_starved_by_our_own_bookings)
{
	static const uint32_t sets[] = {0x1u, 0x6u, 0x7u};

	for (size_t t = 0u; t < ARRAY_SIZE(sets); t++) {
		for (uint32_t off = 0u; off < 125000u; off += 12500u) {
			struct starve_result r;

			starve_measure(off, sets[t], true, &r);
			starve_print(sets[t], true, off, &r);
			zassert_equal(0u, r.refused, "tracked %x fe+%u", sets[t], off);
			zassert_true(r.listen_pm >= 280u, "tracked %x fe+%u: %u pm",
				     sets[t], off, r.listen_pm);
			if (sets[t] == 0x1u) {
				break; /* the phase is the other two's */
			}
		}
	}
}

/* Strength within 10 ms of FE-C, at twice its rate: FE-C's next slot was
 * booked before strength's slot beside it was posted, and strength lost every
 * other window, denied or expired with nothing armed (bench abd2: 93 of about
 * 240 in 30 s). With and without a sweep. */
ZTEST(radiant_sched, test_a_booking_waits_for_the_neighbours_next_slot)
{
	static const uint32_t offs[] = {2500u, 5000u, 7500u, 10000u, 120000u, 122500u};

	for (uint32_t scan = 0u; scan < 2u; scan++) {
		for (size_t i = 0u; i < ARRAY_SIZE(offs); i++) {
			struct starve_result r;

			starve_measure(offs[i], 0x6u, scan != 0u, &r);
			starve_print(0x6u, scan != 0u, offs[i], &r);
			zassert_equal(0u, r.lost[1] + r.lost[2], "sweep %u fe+%u", scan,
				      offs[i]);
		}
	}
}

/*
 * MORE OPERATIONS THAN SESSIONS (bench 2026-12-20..22, about half the runs).
 * FE-C and strength less than one arm lead apart, and the light drifting through
 * both: for the 8 to 20 s that all three lie inside one lead, the last had no
 * session to be booked in and expired every time, however far apart the frames
 * were. It has to ride the grant of the one in front (join_ride()), and a sweep
 * chunk has to end early enough to book what does not. 45 s, one whole pass of
 * the light. Before: 5 to 33 slots lost at these phases.
 */
ZTEST(radiant_sched, test_three_slots_inside_one_lead_are_all_served)
{
	static const uint32_t offs[] = {10000u, 17500u, 110000u, 116000u};

	for (uint32_t scan = 0u; scan < 2u; scan++) {
		for (size_t i = 0u; i < ARRAY_SIZE(offs); i++) {
			struct starve_result r;

			starve_measure(offs[i], 0x7u, scan != 0u, &r);
			starve_print(0x7u, scan != 0u, offs[i], &r);
			zassert_true(r.lost[0] + r.lost[1] + r.lost[2] <= 2u,
				     "sweep %u fe+%u: lost %u %u %u", scan, offs[i],
				     r.lost[0], r.lost[1], r.lost[2]);
		}
	}
}

/*
 * A PAIR HELD AT THE CAP. Two sensors of one period keep their distance for the
 * whole run. From 1.9 to 2.0 ms the later one's window started inside the capped
 * union and its frame came after the close: merged, and heard never (bench
 * 2026-12-22). Now it is left out and gets the window after. Every frame of both
 * is heard at every distance around the cap, 25 us early and late included: on a
 * backend that owns the radio (its merge reach, 328 us, never gets a locked pair
 * this far), on an arbitrated one, and on one that books.
 */
ZTEST(radiant_sched, test_a_pair_apart_by_the_merge_span_hears_every_frame)
{
	static const int32_t jitter[] = {0, 25, -25};
	const uint32_t       periods = 12u;

	for (uint32_t kind = 0u; kind < 3u; kind++) {
		for (uint32_t d = 1600u; d <= 2300u; d += 20u) {
			uint32_t       heard[2] = {0u, 0u};
			radiant_time_t base;

			sched_before(NULL);
			if (kind != 0u) {
				fake_radio_caps_mut()->min_arm_lead_us =
					(uint16_t)SHAPE_LEAD_MPSL;
				fake_radio_caps_mut()->min_arm_lead_in_grant_us = 200u;
				fake_radio_caps_mut()->max_window_us = SHAPE_MAXWIN_MPSL;
				if (kind == 2u) {
					fake_radio_caps_mut()->booking = true;
					fake_radio_book_arbiter(250u, 1400u);
				}
			} else {
				fake_radio_caps_mut()->min_arm_lead_us = 328u;
			}
			bring_up();
			base = radiant_radio_now() + 1000000u;
			log.repost = true;
			log.repost_mask = 0x3u;
			log.repost_window_us = 200u;
			log.repost_period_us = SHAPE_PERIOD_US;
			for (uint8_t ch = 0u; ch < 2u; ch++) {
				log.next_open[ch] = base + ((ch != 0u) ? d : 0u);
				log.follow_on_us[ch] = 4150u;
				post_track(ch, log.next_open[ch], log.next_open[ch] + 200u);
			}
			zassert_ok(radiant_sched_tick());
			for (uint32_t k = 0u; k < periods; k++) {
				const radiant_time_t t = base + 100u +
					(radiant_time_t)k * SHAPE_PERIOD_US;

				air_frame_for(0u, t);
				air_frame_for(1u, t + d + (radiant_time_t)(int64_t)
								  jitter[k % 3u]);
				fake_radio_advance_to(t + SHAPE_PERIOD_US / 2u);
			}
			for (uint32_t i = 0u; i < log.n_rx; i++) {
				zassert_equal(RADIANT_RADIO_STATUS_OK, log.rx[i].status);
				heard[log.rx[i].ch]++;
			}
			zassert_true(heard[0] == periods && heard[1] == periods,
				     "backend %u, %u us apart: heard %u and %u of %u",
				     kind, d, heard[0], heard[1], periods);
			log.repost = false;
			fake_radio_advance_to(radiant_radio_now() + 2u * SHAPE_PERIOD_US);
			finish();
		}
	}
	sched_before(NULL);
}

/* Three tracked, no sweep: no channel loses 16 in a row (a search,
 * RADIANT_CHANNEL_DENY_TO_SEARCH) as the light drifts through the pair. */
ZTEST(radiant_sched, test_three_tracked_channels_without_a_sweep_lose_no_run)
{
	static const uint32_t offs[] = {7500u, 102500u, 110000u, 117500u, 122500u};

	for (size_t i = 0u; i < ARRAY_SIZE(offs); i++) {
		struct starve_result r;

		starve_measure(offs[i], 0x7u, false, &r);
		starve_print(0x7u, false, offs[i], &r);
		zassert_true(r.run_max < 16u, "fe+%u: %u in a row", offs[i], r.run_max);
	}
}

/* Two windows on different RF channels that overlap, or nearly: neither merging
 * nor the second session serves both. They take turns on a booking backend too
 * (ADR 0024), with no sweep running. */
ZTEST(radiant_sched, test_d2_two_unservable_slots_alternate_the_loser)
{
	static const uint32_t offs[] = {100u, 300u, 500u, 800u};

	for (size_t i = 0u; i < ARRAY_SIZE(offs); i++) {
		radiant_time_t base;

		sched_before(NULL);
		fake_radio_caps_mut()->min_arm_lead_us = (uint16_t)SHAPE_LEAD_MPSL;
		fake_radio_caps_mut()->min_arm_lead_in_grant_us = 200u;
		fake_radio_caps_mut()->max_window_us = SHAPE_MAXWIN_MPSL;
		fake_radio_caps_mut()->booking = true;
		fake_radio_caps_mut()->min_arm_lead_elastic_us = SHAPE_EL_LEAD_CONTENDED;
		fake_radio_book_arbiter(250u, 1400u);
		bring_up();
		base = radiant_radio_now() + 1000000u;
		log.repost = true;
		log.repost_mask = 0x3u;
		log.repost_window_us = SHAPE_WINDOW_US;
		log.repost_period_us = SHAPE_PERIOD_US;
		log.rf_index[1] = 26u;
		for (uint8_t ch = 0u; ch < 2u; ch++) {
			log.next_open[ch] = base + ((ch != 0u) ? offs[i] : 0u);
			log.follow_on_us[ch] = 4150u;
			post_track(ch, log.next_open[ch],
				   log.next_open[ch] + (radiant_time_t)SHAPE_WINDOW_US);
		}
		zassert_ok(radiant_sched_tick());
		fake_radio_advance_to(base + 20u * SHAPE_PERIOD_US);
		zassert_true(log.ok_count[0] >= 9u && log.ok_count[1] >= 9u,
			     "+%u us: %u and %u served", offs[i], log.ok_count[0],
			     log.ok_count[1]);
		zassert_true(log.lost_run_max[0] <= 1u && log.lost_run_max[1] <= 1u,
			     "+%u us: %u and %u lost in a row", offs[i],
			     log.lost_run_max[0], log.lost_run_max[1]);
		log.repost = false;
		fake_radio_advance_to(radiant_radio_now() + 2u * SHAPE_PERIOD_US);
		finish();
	}
	sched_before(NULL);
}

/*
 * R1 with the follow-on a real tracked channel carries (4150 us, the
 * acknowledged-reply reserve). Each booking holds its window plus that reserve,
 * so a pair closer than about that overlaps, and the arbiter refuses whichever
 * booking was placed second. A characterization of the bench's 5 ms R1 failure
 * (phase-3b.md), printed, not asserted.
 */
ZTEST(radiant_sched, test_d2_r1_with_a_real_follow_on)
{
	static const uint32_t offsets[] = {3000u, 5000u, 8000u, 12000u, 20000u};

	for (size_t i = 0u; i < ARRAY_SIZE(offsets); i++) {
		struct r1_result r;

		sched_before(NULL);
		shape_el_lead = SHAPE_EL_LEAD_D2;
		log.follow_on_us[0] = 4150u;
		log.follow_on_us[1] = 4150u;
		r1_measure(offsets[i], &r);
		TC_PRINT("r1-fo offset=%u: ch0 ok=%u missed=%u denied=%u ch1 ok=%u "
			 "missed=%u denied=%u overlaps=%u\n", offsets[i], r.ok[0],
			 r.missed[0], log.denied_count[0], r.ok[1], r.missed[1],
			 log.denied_count[1], fake_radio_book_stats()->overlaps);
		shape_el_lead = 0u;
	}
}

/*
 * R1 with the reply reserve AND the arbiter's real margins (phase-3c.md). The
 * MPSL gate holds a tracked request's window plus 250 us before it and, after
 * its 4150 us follow-on, 250 us tail and 750 us end margin, and MPSL keeps up to
 * 0.4 ms between two timeslots: a pair under ~6.6 ms apart overlaps, and the
 * arbiter refuses whichever request reached it second, fresh or booked. On the
 * bench that cost B 70 % and, through the gate's placement order, A 33.5 %.
 *
 * Both slots must be kept at every offset: the later window rides the earlier
 * one's grant rather than asking for air the earlier one already holds. Up to
 * 15 ms, where the two requests no longer touch, as the control.
 */
#define R1_ARB_HEAD_US 250u
#define R1_ARB_TAIL_US 1400u /* 250 tail + 750 end margin + MPSL's 0.4 ms guard */

ZTEST(radiant_sched, test_d2_r1_pair_with_the_reply_reserve_keeps_both_slots)
{
	static const uint32_t offsets[] = {2000u, 5000u, 8000u, 11000u, 12000u, 15000u};

	for (uint32_t scan = 0u; scan < 2u; scan++) {
		for (size_t i = 0u; i < ARRAY_SIZE(offsets); i++) {
			struct r1_result r;
			const struct fake_radio_book_stats *bs;

			sched_before(NULL);
			shape_el_lead = SHAPE_EL_LEAD_D2;
			r1_with_scan = (scan != 0u);
			log.follow_on_us[0] = 4150u;
			log.follow_on_us[1] = 4150u;
			fake_radio_book_arbiter(R1_ARB_HEAD_US, R1_ARB_TAIL_US);
			r1_measure(offsets[i], &r);
			bs = fake_radio_book_stats();
			TC_PRINT("r1-arb scan=%u offset=%u: ch0 ok=%u missed=%u denied=%u "
				 "ch1 ok=%u missed=%u denied=%u overlaps=%u fresh_ref=%u "
				 "rides=%u\n", scan, offsets[i], r.ok[0], r.missed[0],
				 log.denied_count[0], r.ok[1], r.missed[1],
				 log.denied_count[1], bs->overlaps, bs->fresh_refused,
				 bs->rides);
			shape_el_lead = 0u;
			r1_with_scan = false;
			zassert_equal(0u, r.missed[0] + log.denied_count[0],
				      "scan=%u offset %u lost %u",
				      scan, offsets[i], r.missed[0] + log.denied_count[0]);
			zassert_equal(0u, r.missed[1] + log.denied_count[1],
				      "scan=%u offset %u lost %u",
				      scan, offsets[i], r.missed[1] + log.denied_count[1]);
			zassert_true(r.ok[0] >= 11u && r.ok[1] >= 11u,
				     "scan=%u offset %u ok %u/%u",
				     scan, offsets[i], r.ok[0], r.ok[1]);
		}
	}
}

/*
 * Phase 4, F1. Keeping both slots is not enough: each must be kept on air placed
 * a period ahead, or the channel is back on a request made at the arm lead, the
 * exposure ADR 0021 exists to remove. Before this, the earlier channel A was
 * never booked for a pair under ~14 ms: A's booking was put off for B
 * (join_defer), and at B's completion the pass armed A's next slot as a fresh
 * request before book_ahead() could book it.
 *
 * Bound: at most R1_FRESH_MAX fresh fixed arms in the whole run, the
 * acquisition (each channel's first slot may be armed before a booking can be
 * made); every slot after that is booked or rides a held grant. And the earlier
 * channel is never denied, which is ADR 0013 rule 1.
 */
#define R1_FRESH_MAX 2u

ZTEST(radiant_sched, test_d2_r1_pair_is_booked_in_steady_state)
{
	static const uint32_t offsets[] = {2000u,  3000u,  5000u,  8000u,
					   10000u, 12000u, 14000u, 20000u};
	uint32_t bad = 0u;

	for (uint32_t scan = 0u; scan < 2u; scan++) {
		for (size_t i = 0u; i < ARRAY_SIZE(offsets); i++) {
			struct r1_result r;
			const struct fake_radio_book_stats *bs;
			bool ok;

			sched_before(NULL);
			shape_el_lead = SHAPE_EL_LEAD_D2;
			r1_with_scan = (scan != 0u);
			log.follow_on_us[0] = 4150u;
			log.follow_on_us[1] = 4150u;
			fake_radio_book_arbiter(R1_ARB_HEAD_US, R1_ARB_TAIL_US);
			r1_measure(offsets[i], &r);
			bs = fake_radio_book_stats();
			ok = (r.missed[0] + log.denied_count[0] == 0u) &&
			     (r.missed[1] + log.denied_count[1] == 0u) &&
			     bs->fresh_fixed <= R1_FRESH_MAX && r.ok[0] >= 11u &&
			     r.ok[1] >= 11u;
			TC_PRINT("f1-booked scan=%u offset=%u: ch0 ok=%u lost=%u ch1 ok=%u "
				 "lost=%u hits=%u rides=%u fresh=%u fresh_ref=%u "
				 "overlaps=%u %s\n", scan, offsets[i], r.ok[0],
				 r.missed[0] + log.denied_count[0], r.ok[1],
				 r.missed[1] + log.denied_count[1], bs->hits, bs->rides,
				 bs->fresh_fixed, bs->fresh_refused, bs->overlaps,
				 ok ? "ok" : "BAD");
			shape_el_lead = 0u;
			r1_with_scan = false;
			bad += ok ? 0u : 1u;
		}
	}
	zassert_equal(0u, bad, "%u of %u", bad, 2u * (uint32_t)ARRAY_SIZE(offsets));
}

/*
 * Phase 4, F2. A request made long enough to carry a joiner is refused at that
 * length (BLE refused longer requests more, Stage B). The refusal must cost the
 * joiner, never the earlier slot (ADR 0013 rule 1): a joined booking is placed
 * again at plain length, and no fresh request carries a joiner at all. Before
 * this, a fresh request stretched to carry B was refused whole and A lost the
 * slot. R1_F2_REFUSALS long requests refused; B may lose at most that many.
 */
#define R1_F2_REFUSALS 4u

ZTEST(radiant_sched, test_d2_a_refused_joined_request_keeps_the_earlier_slot)
{
	static const uint32_t offsets[] = {3000u, 5000u};
	uint32_t bad = 0u;

	for (uint32_t scan = 0u; scan < 2u; scan++) {
		for (size_t i = 0u; i < ARRAY_SIZE(offsets); i++) {
			struct r1_result r;
			const struct fake_radio_book_stats *bs;
			uint32_t lost0;
			uint32_t lost1;
			bool ok;

			sched_before(NULL);
			shape_el_lead = SHAPE_EL_LEAD_D2;
			r1_with_scan = (scan != 0u);
			log.follow_on_us[0] = 4150u;
			log.follow_on_us[1] = 4150u;
			fake_radio_book_arbiter(R1_ARB_HEAD_US, R1_ARB_TAIL_US);
			/* Longer than one window and its reply reserve: only a
			 * request carrying a joiner (or a scan tail) is refused. */
			fake_radio_book_refuse_long(SHAPE_WINDOW_US + 4150u + 1000u,
						    R1_F2_REFUSALS);
			r1_measure(offsets[i], &r);
			bs = fake_radio_book_stats();
			lost0 = r.missed[0] + log.denied_count[0];
			lost1 = r.missed[1] + log.denied_count[1];
			ok = lost0 == 0u && lost1 <= R1_F2_REFUSALS && r.ok[0] >= 11u;
			TC_PRINT("f2-refused scan=%u offset=%u: ch0 ok=%u lost=%u ch1 ok=%u "
				 "lost=%u replaced=%u fresh_ref=%u fresh=%u %s\n", scan,
				 offsets[i], r.ok[0], lost0, r.ok[1], lost1, bs->replaced,
				 bs->fresh_refused, bs->fresh_fixed, ok ? "ok" : "BAD");
			shape_el_lead = 0u;
			r1_with_scan = false;
			bad += ok ? 0u : 1u;
		}
	}
	zassert_equal(0u, bad, "%u of 4", bad);
}

/*
 * The deaf fraction at 1/2/4/8 tracked channels at the CONTENDED lead the gate
 * uses beside Thread (16 ms + head margin + arm lead), with and without the
 * tail. The fake has no other stack: it cannot refuse extensions or cap a grant
 * at its first bite, so this is the scheduler's shape at that lead and not a
 * Thread measurement. Printed, not asserted (phase-3b.md item 9).
 */

ZTEST(radiant_sched, test_d2_deaf_fraction_at_the_contended_lead)
{
	static const uint8_t counts[] = {1u, 2u, 4u, 8u};

	for (uint32_t tail = 0u; tail < 2u; tail++) {
		for (size_t i = 0u; i < ARRAY_SIZE(counts); i++) {
			struct deaf_shape d;

			sched_before(NULL);
			shape_el_lead = SHAPE_EL_LEAD_CONTENDED;
			shape_tail = (tail != 0u) ? SHAPE_TAIL_US : 0u;
			measure_deaf_shape(counts[i], SHAPE_LEAD_MPSL, 200u,
					   SHAPE_MAXWIN_MPSL, &d);
			shape_el_lead = 0u;
			shape_tail = 0u;
			report_shape(tail ? "contended+tail" : "contended", counts[i], &d);
			TC_PRINT("contended n=%u tail=%u: tail_arms=%u booked=%u fo_max=%u "
				 "overlaps=%u\n", counts[i], tail,
				 radiant_sched_stats_get()->scan_tail,
				 radiant_sched_stats_get()->booked,
				 fake_radio_book_stats()->fo_max,
				 fake_radio_book_stats()->overlaps);
			for (uint8_t ch = 0u; ch < counts[i]; ch++) {
				zassert_equal(0u, log.missed_count[ch], "n=%u tail=%u ch %u",
					      counts[i], tail, ch);
			}
		}
	}
}

/* A longer booking the arbiter refuses still costs exactly its own slot. */
ZTEST(radiant_sched, test_d2_a_refused_tail_booking_costs_exactly_its_own_slot)
{
	struct r1_result r;

	shape_el_lead = SHAPE_EL_LEAD_D2;
	shape_tail = SHAPE_TAIL_US;
	r1_with_scan = true;
	fake_radio_book_refuse_next(1u);
	r1_measure(120000u, &r);
	shape_el_lead = 0u;
	shape_tail = 0u;
	r1_with_scan = false;
	zassert_equal(0u, r.missed[0] + r.missed[1]);
	zassert_equal(1u, log.denied_count[0] + log.denied_count[1], NULL);
}

/* Booking compiled in but the backend says no (caps.booking false): the
 * schedule is master's, band for band. */
ZTEST(radiant_sched, test_d2_without_the_capability_the_schedule_is_masters)
{
	struct deaf_shape d;

	shape_el_lead = 0u;
	measure_deaf_shape(1u, SHAPE_LEAD_MPSL, 200u, SHAPE_MAXWIN_MPSL, &d);
	zassert_true(d.deaf_us >= 2u * SHAPE_LEAD_MPSL, "deaf %u us", d.deaf_us);
	zassert_equal(0u, fake_radio_book_stats()->calls);
}
#endif /* CONFIG_RADIANT_SCHED_BOOKING */

/* ---------------------------------------------------------------------------
 * 0xF7 page 7 (ADR 0022 gate 3): the scheduler's three hand-off counters.
 * Built by the radiant.unit.diag scenario only. The counters are never reset
 * between suites, so every assertion is on a difference.
 * ---------------------------------------------------------------------------
 */
#if defined(CONFIG_RADIANT_DIAG_COUNTERS)
#include <radiant/radiant_diag.h>

/* Channel 0's window ends; channel 1's, posted with time to spare, opens
 * 5 ms later. With the first terminal `delay_us` late, the second is armed
 * after its own start. */
static void diag_two_windows(uint32_t delay_us)
{
	radiant_time_t t0;

	bring_up();
	fake_radio_set_rx_terminal_delay_us(delay_us);
	t0 = radiant_radio_now();
	post_track(0u, t0 + 10000u, t0 + 10200u);
	post_track(1u, t0 + 15200u, t0 + 25200u);
	zassert_ok(radiant_sched_tick());
	fake_radio_advance_to(t0 + 30000u);
	zassert_ok(radiant_sched_tick());
	fake_radio_restore_delays();
	fake_radio_advance_to(t0 + 80000u);
}

ZTEST(radiant_sched, test_diag_a_window_armed_on_time_is_not_late)
{
	const struct radiant_diag_core *dc = radiant_diag_core_get();
	uint32_t late0 = dc->trk_open_late;

	diag_two_windows(0u);
	zassert_equal(late0, dc->trk_open_late);
	finish();
}

/* The gate-3 mechanism in miniature: the terminal before a tracked window
 * runs long, and the tracked window is armed opening past its start. */
ZTEST(radiant_sched, test_diag_a_late_terminal_makes_the_next_open_late)
{
	const struct radiant_diag_core *dc = radiant_diag_core_get();
	uint32_t late0 = dc->trk_open_late;

	diag_two_windows(8000u);
	zassert_equal(late0 + 1u, dc->trk_open_late);
	zassert_true(dc->trk_open_late_max_us >= 2800u, "lateness %u us", dc->trk_open_late_max_us);
	finish();
}

/* A window posted for "now" (an ack window, say) is clipped by the arming
 * lead by construction; that is the poster's choice, not a late scheduler. */
ZTEST(radiant_sched, test_diag_a_window_posted_for_now_is_not_late)
{
	const struct radiant_diag_core *dc = radiant_diag_core_get();
	uint32_t late0 = dc->trk_open_late;
	radiant_time_t t0;

	bring_up();
	t0 = radiant_radio_now();
	post_track(0u, t0, t0 + 5000u);
	zassert_ok(radiant_sched_tick());
	fake_radio_advance_to(t0 + 10000u);
	zassert_equal(late0, dc->trk_open_late);
	finish();
}

/* A bounded receive that expires while a scan chunk holds the radio. */
ZTEST(radiant_sched, test_diag_a_window_missed_behind_a_scan_chunk_is_counted)
{
	const struct radiant_diag_core *dc = radiant_diag_core_get();
	uint32_t missed0 = dc->trk_missed_behind_scan;
	struct radiant_sched_rx r;
	radiant_time_t t0;

	bring_up();
	t0 = radiant_radio_now();
	rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), search_filter,
		    8u, t0, RADIANT_TIME_NEVER);
	r.chunk_us = 50000u;
	zassert_ok(radiant_sched_request_rx(31u, &r));
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());

	/* Posted, then no pass until long after its close. */
	post_track(0u, t0 + 2000u, t0 + 2200u);
	fake_radio_advance_to(t0 + 10000u);
	zassert_ok(radiant_sched_tick());
	zassert_equal(missed0 + 1u, dc->trk_missed_behind_scan);
	finish();
}

#if !defined(CONFIG_CPU_CORTEX_M_HAS_DWT)
/*
 * 0xF7 page 9 field 3 (2026-11-16): done() callbacks are summed per scheduler
 * entry. Most run from a backend callback (a window's terminal), which set
 * in_pass for its body; until the fix the pass that body ends with cleared
 * the sum before anything reported it, so the field read 0 on hardware.
 * Needs the simulated cycle clock, so not on a target with DWT.
 */
ZTEST(radiant_sched, test_diag_done_callbacks_are_summed_per_entry)
{
	const struct radiant_diag_core *dc = radiant_diag_core_get();
	radiant_time_t t0;
	radiant_time_t open;

	bring_up();
	radiant_diag_core_reset();
	log.done_cycles = 1000u;
	t0 = radiant_radio_now();
	open = t0 + 100000u;

	/* Two channels in one window: its terminal tells both, in one entry. */
	post_track(0u, open, open + TEST_WINDOW_US);
	post_track(1u, open, open + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	zassert_equal(2u, fake_radio_arm(0u)->n_filters);
	fake_radio_advance_to(open + TEST_WINDOW_US + 1000u);
	zassert_equal(1u, log.ok_count[0]);
	zassert_equal(1u, log.ok_count[1]);
	zassert_equal(2000u, dc->pb_done_max_cyc);

	/* A later entry with one callback neither adds to it nor replaces it. */
	post_track(0u, open + 200000u, open + 200000u + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	fake_radio_advance_to(open + 200000u + TEST_WINDOW_US + 1000u);
	zassert_equal(2u, log.ok_count[0]);
	zassert_equal(2000u, dc->pb_done_max_cyc);

	/* A pass's own callback (an expiry in the sweep) still folds at the
	 * pass's end. */
	log.done_cycles = 5000u;
	post_track(1u, open + 300000u, open + 300000u + TEST_WINDOW_US);
	fake_radio_advance_to(open + 400000u);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, log.missed_count[1]);
	zassert_equal(5000u, dc->pb_done_max_cyc);

	log.done_cycles = 0u;
	finish();
}

/* A callback entry nested inside a pass (the backend completes the operation
 * while the pass that armed it is still running) is not an entry of its own:
 * its callback counts once, into the owning pass's sum. */
ZTEST(radiant_sched, test_diag_a_nested_entrys_callback_counts_once_in_the_pass)
{
	const struct radiant_diag_core *dc = radiant_diag_core_get();
	radiant_time_t open;

	bring_up();
	radiant_diag_core_reset();
	log.done_cycles = 1000u;
	open = radiant_radio_now() + 100000u;

	post_track(0u, open, open + TEST_WINDOW_US);
	log.end_in_armed = true;
	zassert_ok(radiant_sched_tick());
	zassert_false(log.end_in_armed, "armed() never ran");
	zassert_equal(1u, log.ok_count[0]);
	zassert_equal(1u, log.n_done);
	/* Once: a nested entry that folded as well would still read 1000, but
	 * one that also opened would read 0 and a double sum 2000. */
	zassert_equal(1000u, dc->pb_done_max_cyc);

	log.done_cycles = 0u;
	finish();
}
#endif /* !CONFIG_CPU_CORTEX_M_HAS_DWT */

static uint32_t diag_stale_sum(const struct radiant_diag_core *dc)
{
	return dc->stale_rx_frame + dc->stale_rx_end + dc->stale_rx_filter +
	       dc->stale_tx + dc->stale_ed;
}

/* 0xF7 page 12: each stale-event site has its own counter, and the split adds
 * up to radiant_sched_stats.stale_events (page 11 field 5). */
ZTEST(radiant_sched, test_diag_stale_events_are_split_by_site)
{
	const struct radiant_diag_core *dc = radiant_diag_core_get();
	struct fake_radio_air air;
	radiant_time_t t0;
	radiant_time_t open;
	radiant_time_t close;
	uint32_t op;
	uint32_t frame0, filter0, tx0, sum0;
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t n;

	bring_up(); /* zeroes radiant_sched_stats */
	frame0 = dc->stale_rx_frame;
	filter0 = dc->stale_rx_filter;
	tx0 = dc->stale_tx;
	sum0 = diag_stale_sum(dc);
	t0 = radiant_radio_now();
	open = t0 + 100000u;
	close = open + TEST_WINDOW_US;

	post_track(0u, open, close);
	zassert_ok(radiant_sched_tick());
	op = fake_radio_arm(0u)->op;

	n = fake_radio_build_ant_frame(frame, TEST_DEVNUM_BASE, TEST_DEV_TYPE,
				       TEST_TRANS_TYPE, test_payload);
	fake_radio_air_init(&air);
	air.t_sync = open + 100u;
	air.len = n;
	memcpy(air.bytes, frame, n);

	/* The live window, a filter index it never had. */
	fake_radio_advance_to(open + 200u);
	zassert_ok(fake_radio_inject_late_rx(op, &air, 5u));
	zassert_equal(filter0 + 1u, dc->stale_rx_filter);
	zassert_equal(0u, log.n_rx);

	/* After its end: a frame, and a transmit event, for the dead op. */
	fake_radio_advance_to(close + 1000u);
	zassert_ok(fake_radio_inject_late_rx(op, &air, 0u));
	zassert_ok(fake_radio_inject_late_tx(op, RADIANT_RADIO_STATUS_OK));
	zassert_equal(frame0 + 1u, dc->stale_rx_frame);
	zassert_equal(tx0 + 1u, dc->stale_tx);
	zassert_equal(0u, log.n_rx);

	zassert_equal(radiant_sched_stats_get()->stale_events,
		      diag_stale_sum(dc) - sum0);
	finish();
}

/* The routine stale event: a preemption's ABORTED terminal lands in rx_end. */
ZTEST(radiant_sched, test_diag_a_preemptions_terminal_is_a_stale_rx_end)
{
	const struct radiant_diag_core *dc = radiant_diag_core_get();
	struct radiant_sched_tx t;
	radiant_time_t open;
	uint32_t end0, sum0;

	bring_up();
	end0 = dc->stale_rx_end;
	sum0 = diag_stale_sum(dc);
	open = radiant_radio_now() + 100000u;

	post_track(0u, open, open + 50000u);
	zassert_ok(radiant_sched_tick());
	fake_radio_advance_to(open + 1000u);
	tx_req_init(&t, 2u, open + 20000u);
	zassert_ok(radiant_sched_request_tx(2u, &t));
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, radiant_sched_stats_get()->preempted);
	fake_radio_advance_past_tx(t.t_sync_at);

	zassert_equal(1u, radiant_sched_stats_get()->stale_events);
	zassert_equal(end0 + 1u, dc->stale_rx_end);
	zassert_equal(1u, diag_stale_sum(dc) - sum0);
	finish();
}
#endif /* CONFIG_RADIANT_DIAG_COUNTERS */

#if defined(CONFIG_RADIANT_SCHED_DIAG)
/* ---------------------------------------------------------------------------
 * CONFIG_RADIANT_SCHED_DIAG: the winner the scheduler names for a lost slot
 * (radiant_sched_diag.h; owner ruling 74). The bookkeeping itself is
 * test_sched_diag.c's; these pin that each reporting path names the party
 * that really had the radio, since a wrong name sends the fix to the wrong
 * place.
 * ---------------------------------------------------------------------------
 */
#include <radiant/radiant_sched_diag.h>

static void diag_expect(uint8_t ch, enum radiant_sched_done why,
			enum radiant_sched_diag_win win, uint8_t win_ch)
{
	struct radiant_sched_diag_loss l;

	zassert_true(radiant_sched_diag_last(ch, &l), "channel %u", ch);
	zassert_equal(why, l.why, "channel %u why %u", ch, l.why);
	zassert_equal(win, l.win, "channel %u win %u", ch, l.win);
	zassert_equal(win_ch, l.win_ch, "channel %u win_ch %u", ch, l.win_ch);
}

/* An open window displaced by another channel's transmit names that transmit. */
ZTEST(radiant_sched, test_diag_a_preempted_window_names_the_transmit)
{
	struct radiant_sched_tx t;
	radiant_time_t          open;

	bring_up();
	open = radiant_radio_now() + 100000u;
	post_track(0u, open, open + 50000u);
	zassert_ok(radiant_sched_tick());
	fake_radio_advance_to(open + 1000u);

	tx_req_init(&t, 2u, open + 20000u);
	zassert_ok(radiant_sched_request_tx(2u, &t));
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, log.aborted_count[0]);
	diag_expect(0u, RADIANT_SCHED_DONE_ABORTED, RADIANT_SCHED_DIAG_WIN_TX, 2u);

	fake_radio_advance_past_tx(t.t_sync_at);
	finish();
}

/* A window that expires while a transmit (never displaced) holds the radio
 * names it. */
ZTEST(radiant_sched, test_diag_a_window_expired_behind_a_transmit_names_it)
{
	struct radiant_sched_tx t;
	radiant_time_t          t0;

	bring_up();
	t0 = radiant_radio_now();
	tx_req_init(&t, 3u, t0 + 100000u);
	zassert_ok(radiant_sched_request_tx(3u, &t));
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());

	post_track(1u, t0 + 99000u, t0 + 99500u);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count(), "a transmit is never displaced");
	fake_radio_advance_to(t0 + 99600u);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, log.missed_count[1]);
	diag_expect(1u, RADIANT_SCHED_DONE_MISSED, RADIANT_SCHED_DIAG_WIN_TX, 3u);

	fake_radio_advance_past_tx(t.t_sync_at);
	finish();
}

/* A member re-posting over a shared window cuts the other member's share:
 * the winner is that member's re-post. */
ZTEST(radiant_sched, test_diag_a_repost_over_a_merged_window_names_the_member)
{
	struct radiant_sched_tx t;
	radiant_time_t          open;

	bring_up();
	open = radiant_radio_now() + 100000u;
	post_track(0u, open, open + TEST_WINDOW_US);
	post_track(1u, open + 40u, open + 40u + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	zassert_equal(1u, fake_radio_arm_count());
	zassert_equal(2u, fake_radio_arm(0u)->n_filters);
	fake_radio_advance_to(open + 100u);

	tx_req_init(&t, 1u, open + 20000u);
	zassert_ok(radiant_sched_request_tx(1u, &t));
	zassert_equal(1u, log.aborted_count[0]);
	zassert_equal(0u, log.aborted_count[1], "the re-poster is not told");
	diag_expect(0u, RADIANT_SCHED_DONE_ABORTED, RADIANT_SCHED_DIAG_WIN_REPOST, 1u);

	zassert_ok(radiant_sched_tick());
	fake_radio_advance_past_tx(t.t_sync_at);
	finish();
}

/* An arbiter's refusal is the arbiter's, whatever else is going on. */
ZTEST(radiant_sched, test_diag_a_denied_arm_names_the_arbiter)
{
	radiant_time_t open;

	bring_up();
	open = radiant_radio_now() + 100000u;
	fake_radio_force_next_arm(RADIANT_RADIO_EDENIED);
	post_track(0u, open, open + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	diag_expect(0u, RADIANT_SCHED_DONE_DENIED, RADIANT_SCHED_DIAG_WIN_ARBITER,
		    RADIANT_SCHED_CH_NONE);
	finish();
}

/* An ETIME refusal with no operation before it in the pass is a late arm. */
ZTEST(radiant_sched, test_diag_an_etime_refusal_with_nothing_before_it_is_late)
{
	radiant_time_t open;

	bring_up();
	open = radiant_radio_now() + 100000u;
	post_track(0u, open, open + TEST_WINDOW_US);
	fake_radio_force_next_arm(RADIANT_RADIO_ETIME);
	zassert_ok(radiant_sched_tick());
	diag_expect(0u, RADIANT_SCHED_DONE_MISSED, RADIANT_SCHED_DIAG_WIN_LATE,
		    RADIANT_SCHED_CH_NONE);
	finish_forced(1u, 0u);
}

/* A backend's own ABORTED terminal (the MPSL grant ending under it, an
 * abort from outside the scheduler) is the backend's. */
ZTEST(radiant_sched, test_diag_a_backend_abort_names_the_backend)
{
	radiant_time_t open;

	bring_up();
	open = radiant_radio_now() + 100000u;
	post_track(0u, open, open + TEST_WINDOW_US);
	zassert_ok(radiant_sched_tick());
	fake_radio_advance_to(open + 100u);
	zassert_ok(radiant_radio_abort());
	zassert_equal(1u, log.aborted_count[0]);
	diag_expect(0u, RADIANT_SCHED_DONE_ABORTED, RADIANT_SCHED_DIAG_WIN_BACKEND,
		    RADIANT_SCHED_CH_NONE);
	finish();
}
#endif /* CONFIG_RADIANT_SCHED_DIAG */

#if defined(CONFIG_RADIANT_BURST_GIVE_WAY)
/*
 * A TRANSMIT THAT CAN WAIT gives way to another channel's running exchange (ADR
 * 0021 decision 13): not in the window that waits for its next frame, not at the
 * transmit which follows that, and not where arming it would cut the window. It
 * is MISSED at once and the window keeps its slot. Clear of both, or not marked,
 * it is sent.
 */
ZTEST(radiant_sched, test_a_transmit_that_can_wait_gives_way_to_an_exchange)
{
	static const struct {
		int32_t at; /* from the window's open; it closes at +500 */
		bool    may_wait;
		bool    exchange;
		bool    waits;
	} rows[] = {
		{-3000, true, true, false},
		{250, true, true, true},
		{600, true, true, true},   /* the window would be cut short */
		{1800, true, true, true},  /* the exchange's own next transmit */
		{6000, true, true, false},
		{250, false, true, false}, /* packet 1 and later */
		{250, true, false, false}, /* a tracked window */
	};

	for (size_t i = 0u; i < ARRAY_SIZE(rows); i++) {
		struct radiant_sched_rx r;
		struct radiant_sched_tx t;
		radiant_time_t          t0;

		sched_before(NULL);
		bring_up();
		t0 = radiant_radio_now() + 60000u;
		rx_req_init(&r, radiant_frame_format(RADIANT_FRAME_CFG_TRACKING),
			    &track_filter[1], 1u, t0, t0 + 500u);
		r.exchange = rows[i].exchange;
		r.next_tx_us = 1300u;
		tx_req_init(&t, 0u, t0 + (radiant_time_t)(int64_t)rows[i].at);
		t.may_wait = rows[i].may_wait;
		zassert_ok(radiant_sched_request_rx(1u, &r));
		zassert_ok(radiant_sched_request_tx(0u, &t));
		zassert_ok(radiant_sched_tick());

		zassert_equal(rows[i].waits ? 1u : 0u, radiant_sched_stats_get()->gave_way,
			      "row %u", (unsigned)i);
		zassert_equal(rows[i].waits ? 1u : 0u, log.missed_count[0], "row %u",
			      (unsigned)i);
		fake_radio_advance_to(t0 + 10000u);
		if (rows[i].waits) {
			zassert_equal(0u, log.missed_count[1] + log.aborted_count[1],
				      "row %u: the window lost its slot", (unsigned)i);
		}
		finish();
	}
}
#endif /* CONFIG_RADIANT_BURST_GIVE_WAY */
