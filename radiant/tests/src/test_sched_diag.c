/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original clean-room work, written against
 * radiant/include/radiant/radiant_sched_diag.h.
 *
 * The lost-slot diagnostic's bookkeeping (CONFIG_RADIANT_SCHED_DIAG, owner
 * ruling 74). A bench reading of it decides where the next fix goes, so the
 * ways it could mislead are what these cases pin:
 *   - a winner charged to the wrong loss: a role report must take the
 *     scheduler's record for THIS loss once, and a loss with no record must
 *     read "none", not the previous loss's winner;
 *   - a winner table that silently forgets: past four distinct winners the
 *     rest are counted, not dropped;
 *   - a FAIL_RADIO event quoting a winner it does not have (a refusal at
 *     post has no loss record of its own);
 *   - an event queue that grows without bound or loses count of overflow.
 * The scheduler's half (which winner it names) is in test_sched.c. Exists
 * only where the option is compiled in (radiant.unit.diag).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/ztest.h>

#if defined(CONFIG_RADIANT_SCHED_DIAG)

#include <radiant/radiant_sched.h>
#include <radiant/radiant_sched_diag.h>

static void sched_diag_before(void *f)
{
	ARG_UNUSED(f);
	radiant_sched_diag_reset();
}

ZTEST_SUITE(radiant_sched_diag, NULL, NULL, sched_diag_before, NULL, NULL);

/* The role report charges the scheduler's winner for this loss, once. */
ZTEST(radiant_sched_diag, test_a_role_report_takes_its_own_loss_winner_once)
{
	struct radiant_sched_diag_chan c;
	struct radiant_sched_diag_loss l;

	radiant_sched_diag_loss(3u, RADIANT_SCHED_DONE_MISSED,
				RADIANT_SCHED_DIAG_WIN_RX, 5u);
	zassert_true(radiant_sched_diag_last(3u, &l));
	zassert_equal(RADIANT_SCHED_DONE_MISSED, l.why);
	zassert_equal(RADIANT_SCHED_DIAG_WIN_RX, l.win);
	zassert_equal(5u, l.win_ch);
	zassert_equal(1u, l.fresh);

	radiant_sched_diag_role(3u, RADIANT_SCHED_DIAG_ROLE_TRACK,
				RADIANT_SCHED_DONE_MISSED);
	/* A second report with no new record: the winner is unknown. */
	radiant_sched_diag_role(3u, RADIANT_SCHED_DIAG_ROLE_TRACK,
				RADIANT_SCHED_DONE_MISSED);

	zassert_true(radiant_sched_diag_take(3u, &c));
	zassert_equal(2u, c.lost[RADIANT_SCHED_DIAG_ROLE_TRACK]
				[RADIANT_SCHED_DIAG_WHY_MISSED]);
	zassert_equal(RADIANT_SCHED_DIAG_WIN_RX, c.top[0][0].win);
	zassert_equal(5u, c.top[0][0].ch);
	zassert_equal(1u, c.top[0][0].n);
	zassert_equal(RADIANT_SCHED_DIAG_WIN_NONE, c.top[0][1].win);
	zassert_equal(RADIANT_SCHED_CH_NONE, c.top[0][1].ch);
	zassert_equal(1u, c.top[0][1].n);
}

/* A record of a different outcome is not this loss's. */
ZTEST(radiant_sched_diag, test_a_record_of_another_outcome_is_not_charged)
{
	struct radiant_sched_diag_chan c;
	struct radiant_sched_diag_loss l;

	radiant_sched_diag_loss(1u, RADIANT_SCHED_DONE_DENIED,
				RADIANT_SCHED_DIAG_WIN_ARBITER, RADIANT_SCHED_CH_NONE);
	radiant_sched_diag_role(1u, RADIANT_SCHED_DIAG_ROLE_XFER,
				RADIANT_SCHED_DONE_ABORTED);
	zassert_true(radiant_sched_diag_take(1u, &c));
	zassert_equal(1u, c.lost[RADIANT_SCHED_DIAG_ROLE_XFER]
				[RADIANT_SCHED_DIAG_WHY_ABORTED]);
	zassert_equal(RADIANT_SCHED_DIAG_WIN_NONE, c.top[1][0].win);
	/* Still fresh for the report it belongs to. */
	zassert_true(radiant_sched_diag_last(1u, &l));
	zassert_equal(1u, l.fresh);
}

/* OK is no loss, an unknown channel or role is ignored, and an empty
 * channel reads as nothing. */
ZTEST(radiant_sched_diag, test_ok_and_out_of_range_reports_count_nothing)
{
	struct radiant_sched_diag_chan c;
	struct radiant_sched_diag_loss l;

	radiant_sched_diag_loss(2u, RADIANT_SCHED_DONE_OK,
				RADIANT_SCHED_DIAG_WIN_RX, 1u);
	zassert_false(radiant_sched_diag_last(2u, &l));
	radiant_sched_diag_role(2u, RADIANT_SCHED_DIAG_ROLE_TRACK,
				RADIANT_SCHED_DONE_OK);
	radiant_sched_diag_role(2u, RADIANT_SCHED_DIAG_ROLE_COUNT,
				RADIANT_SCHED_DONE_MISSED);
	radiant_sched_diag_role(RADIANT_SCHED_MAX_CHANNELS,
				RADIANT_SCHED_DIAG_ROLE_TRACK,
				RADIANT_SCHED_DONE_MISSED);
	radiant_sched_diag_xfer_fail(RADIANT_SCHED_MAX_CHANNELS,
				     RADIANT_SCHED_DIAG_SUB_TX, 0u, 0u, false, 0u);
	zassert_false(radiant_sched_diag_take(2u, &c));
	zassert_false(radiant_sched_diag_take(RADIANT_SCHED_MAX_CHANNELS, &c));
	zassert_false(radiant_sched_diag_last(RADIANT_SCHED_MAX_CHANNELS, &l));
}

/* Four distinct winners keep their identity; the fifth is counted as rest.
 * Roles other than TRACK and XFER keep no winners. */
ZTEST(radiant_sched_diag, test_past_four_winners_the_rest_are_counted)
{
	struct radiant_sched_diag_chan c;

	for (uint8_t w = 0u; w < 5u; w++) {
		radiant_sched_diag_loss(0u, RADIANT_SCHED_DONE_ABORTED,
					RADIANT_SCHED_DIAG_WIN_TX, (uint8_t)(10u + w));
		radiant_sched_diag_role(0u, RADIANT_SCHED_DIAG_ROLE_XFER,
					RADIANT_SCHED_DONE_ABORTED);
	}
	radiant_sched_diag_loss(0u, RADIANT_SCHED_DONE_ABORTED,
				RADIANT_SCHED_DIAG_WIN_TX, 10u);
	radiant_sched_diag_role(0u, RADIANT_SCHED_DIAG_ROLE_XFER,
				RADIANT_SCHED_DONE_ABORTED);
	radiant_sched_diag_loss(0u, RADIANT_SCHED_DONE_MISSED,
				RADIANT_SCHED_DIAG_WIN_SCAN, 20u);
	radiant_sched_diag_role(0u, RADIANT_SCHED_DIAG_ROLE_OTHER,
				RADIANT_SCHED_DONE_MISSED);

	zassert_true(radiant_sched_diag_take(0u, &c));
	zassert_equal(6u, c.lost[RADIANT_SCHED_DIAG_ROLE_XFER]
				[RADIANT_SCHED_DIAG_WHY_ABORTED]);
	zassert_equal(1u, c.lost[RADIANT_SCHED_DIAG_ROLE_OTHER]
				[RADIANT_SCHED_DIAG_WHY_MISSED]);
	zassert_equal(10u, c.top[1][0].ch);
	zassert_equal(2u, c.top[1][0].n);
	zassert_equal(13u, c.top[1][3].ch);
	zassert_equal(1u, c.win_rest[1]);
	zassert_equal(0u, c.top[0][0].n);
	zassert_equal(0u, c.win_rest[0]);
	/* Taken means cleared. */
	zassert_false(radiant_sched_diag_take(0u, &c));
}

/* A FAIL_RADIO from a reported terminal quotes that loss's winner; one from a
 * refusal at post quotes none, even with an older record standing. */
ZTEST(radiant_sched_diag, test_a_failure_quotes_a_winner_only_from_its_own_loss)
{
	struct radiant_sched_diag_event e;
	struct radiant_sched_diag_chan c;

	radiant_sched_diag_loss(4u, RADIANT_SCHED_DONE_MISSED,
				RADIANT_SCHED_DIAG_WIN_OWN, 7u);
	radiant_sched_diag_xfer_fail(4u, RADIANT_SCHED_DIAG_SUB_TX, 0u, 0u, true,
				     1234u);
	radiant_sched_diag_xfer_fail(4u, RADIANT_SCHED_DIAG_SUB_ARM, 2u, 2u, false,
				     1300u);
	radiant_sched_diag_xfer_fail(4u, RADIANT_SCHED_DIAG_SUB_ACKWIN, 1u, 2u, true,
				     1400u);

	zassert_true(radiant_sched_diag_event_pop(&e));
	zassert_equal(1234u, e.t_ms);
	zassert_equal(4u, e.ch);
	zassert_equal(RADIANT_SCHED_DIAG_SUB_TX, e.sub);
	zassert_equal(1u, e.has_loss);
	zassert_equal(RADIANT_SCHED_DONE_MISSED, e.why);
	zassert_equal(RADIANT_SCHED_DIAG_WIN_OWN, e.win);
	zassert_equal(7u, e.win_ch);

	zassert_true(radiant_sched_diag_event_pop(&e));
	zassert_equal(RADIANT_SCHED_DIAG_SUB_ARM, e.sub);
	zassert_equal(0u, e.has_loss);
	zassert_equal(RADIANT_SCHED_DIAG_WIN_NONE, e.win);
	zassert_equal(RADIANT_SCHED_CH_NONE, e.win_ch);
	zassert_equal(2u, e.acked);

	zassert_true(radiant_sched_diag_event_pop(&e));
	zassert_equal(RADIANT_SCHED_DIAG_SUB_ACKWIN, e.sub);
	zassert_equal(1u, e.acked);
	zassert_equal(2u, e.on_air);
	zassert_false(radiant_sched_diag_event_pop(&e));

	zassert_true(radiant_sched_diag_take(4u, &c));
	zassert_equal(1u, c.fail[RADIANT_SCHED_DIAG_SUB_TX]);
	zassert_equal(1u, c.fail[RADIANT_SCHED_DIAG_SUB_ARM]);
	zassert_equal(1u, c.fail[RADIANT_SCHED_DIAG_SUB_ACKWIN]);
	zassert_equal(4u, c.fail_pkts_on_air);
}

/* The queue holds eight; the ninth is counted, and the count is read once. */
ZTEST(radiant_sched_diag, test_a_full_event_queue_counts_what_it_drops)
{
	struct radiant_sched_diag_event e;
	struct radiant_sched_diag_chan c;
	uint32_t n = 0u;

	for (uint32_t i = 0u; i < RADIANT_SCHED_DIAG_RING + 3u; i++) {
		radiant_sched_diag_xfer_fail(6u, RADIANT_SCHED_DIAG_SUB_TX, 0u, 0u,
					     false, i);
	}
	zassert_equal(3u, radiant_sched_diag_events_dropped());
	zassert_equal(0u, radiant_sched_diag_events_dropped());
	while (radiant_sched_diag_event_pop(&e)) {
		zassert_equal(n, e.t_ms, "oldest first");
		n++;
	}
	zassert_equal(RADIANT_SCHED_DIAG_RING, n);
	/* Every failure is still in the table. */
	zassert_true(radiant_sched_diag_take(6u, &c));
	zassert_equal(RADIANT_SCHED_DIAG_RING + 3u, c.fail[RADIANT_SCHED_DIAG_SUB_TX]);
}

/* The bench reads this line by eye and by script: its shape is pinned. */
ZTEST(radiant_sched_diag, test_the_report_line_shows_only_what_moved)
{
	struct radiant_sched_diag_chan c;
	char buf[200];
	size_t n;

	radiant_sched_diag_loss(2u, RADIANT_SCHED_DONE_MISSED,
				RADIANT_SCHED_DIAG_WIN_OWN, 2u);
	radiant_sched_diag_role(2u, RADIANT_SCHED_DIAG_ROLE_XFER,
				RADIANT_SCHED_DONE_MISSED);
	radiant_sched_diag_loss(2u, RADIANT_SCHED_DONE_ABORTED,
				RADIANT_SCHED_DIAG_WIN_TX, 9u);
	radiant_sched_diag_role(2u, RADIANT_SCHED_DIAG_ROLE_TRACK,
				RADIANT_SCHED_DONE_ABORTED);
	radiant_sched_diag_loss(2u, RADIANT_SCHED_DONE_DENIED,
				RADIANT_SCHED_DIAG_WIN_ARBITER, RADIANT_SCHED_CH_NONE);
	radiant_sched_diag_role(2u, RADIANT_SCHED_DIAG_ROLE_TRACK,
				RADIANT_SCHED_DONE_DENIED);
	radiant_sched_diag_xfer_fail(2u, RADIANT_SCHED_DIAG_SUB_TX, 0u, 0u, true, 0u);
	(void)radiant_sched_diag_event_pop(&(struct radiant_sched_diag_event){ 0 });

	zassert_true(radiant_sched_diag_take(2u, &c));
	n = radiant_sched_diag_format(2u, &c, buf, sizeof(buf));
	zassert_equal(strlen(buf), n);
	zassert_str_equal("ch=2 trk=0/1/1/0 xfer=1/0/0/0 | trk_win tx9:1 arb:1"
			  " | xfer_win own2:1"
			  " | fail tx=1 ackwin=0 arm=0 wdog=0 ackdata=0 on_air=0",
			  buf);

	/* A short buffer is cut, terminated, and its length is what fits. */
	n = radiant_sched_diag_format(2u, &c, buf, 12u);
	zassert_equal(11u, n);
	zassert_str_equal("ch=2 trk=0/", buf);
}

/* A burst's air is charged to the class packet 0 was armed under, a failure
 * before packet 0 went out to none, and the event carries what was missing. */
ZTEST(radiant_sched_diag, test_a_bursts_air_is_charged_to_the_class_it_was_sent_under)
{
	struct radiant_sched_diag_event e;
	struct radiant_sched_diag_chan c;
	char buf[280];

	radiant_sched_diag_air_booked(4u, RADIANT_SCHED_DIAG_AIR_FULL);
	radiant_sched_diag_air_booked(4u, RADIANT_SCHED_DIAG_AIR_NEAR);
	radiant_sched_diag_air_sent(4u, RADIANT_SCHED_DIAG_AIR_NEAR, 5u, -12345);
	radiant_sched_diag_air_short(4u, true, 777);
	radiant_sched_diag_xfer_fail(4u, RADIANT_SCHED_DIAG_SUB_TX, 1u, 1u, true, 9u);
	zassert_true(radiant_sched_diag_event_pop(&e));
	zassert_equal(RADIANT_SCHED_DIAG_AIR_NEAR, e.burst.air);
	zassert_equal(5u, e.burst.near_ch);
	zassert_equal(-12345, e.burst.near_us);
	zassert_equal(1u, e.burst.held);
	zassert_equal(777, e.burst.short_us);

	/* A new burst starts clean; this one never went out. */
	radiant_sched_diag_air_sent(4u, RADIANT_SCHED_DIAG_AIR_FULL,
				    RADIANT_SCHED_CH_NONE, 0);
	radiant_sched_diag_xfer_fail(4u, RADIANT_SCHED_DIAG_SUB_TX, 0u, 0u, true, 10u);
	zassert_true(radiant_sched_diag_event_pop(&e));
	zassert_equal(0, e.burst.short_us);

	zassert_true(radiant_sched_diag_take(4u, &c));
	(void)radiant_sched_diag_format(4u, &c, buf, sizeof(buf));
	zassert_not_null(strstr(buf, " | air full=1:1/0 near=1:1/1"), "%s", buf);
	zassert_str_equal("?", radiant_sched_diag_air_name(RADIANT_SCHED_DIAG_AIR_COUNT));
}

ZTEST(radiant_sched_diag, test_names_never_return_null)
{
	zassert_str_equal("rx", radiant_sched_diag_win_name(RADIANT_SCHED_DIAG_WIN_RX));
	zassert_str_equal("arb",
			  radiant_sched_diag_win_name(RADIANT_SCHED_DIAG_WIN_ARBITER));
	zassert_str_equal("?", radiant_sched_diag_win_name(RADIANT_SCHED_DIAG_WIN_COUNT));
	zassert_str_equal("ackwin",
			  radiant_sched_diag_sub_name(RADIANT_SCHED_DIAG_SUB_ACKWIN));
	zassert_str_equal("?", radiant_sched_diag_sub_name(RADIANT_SCHED_DIAG_SUB_COUNT));
	zassert_str_equal("missed", radiant_sched_diag_why_name(RADIANT_SCHED_DONE_MISSED));
	zassert_str_equal("-", radiant_sched_diag_why_name(RADIANT_SCHED_DONE_OK));
	zassert_str_equal("?", radiant_sched_diag_why_name(0xEEu));
}

#endif /* CONFIG_RADIANT_SCHED_DIAG */
