/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The heart-rate node's channel owner and off-body standby
 * (src/hrm_standby.c), one rule per case.
 *
 * The harness plays main.c's part: it runs a step, carries out the actions the
 * way node_tick_fn()/ant_apply() do against a fake channel (open/close accepted
 * or refused), and delivers EVENT_CHANNEL_CLOSED when the test says the stack
 * finished the close. Time is a variable in ms.
 */

#include <stdint.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "hrm_standby.h"

#define GRACE_MS 15000u
#define TICK_MS  500u

struct rig {
	struct hrm_standby sb;
	bool refuse_open;
	bool refuse_close;
	unsigned opens;
	unsigned closes;
	unsigned enters;
	unsigned leaves;
};

static struct rig r;

static void rig_init(bool standby, bool suppress, uint32_t now)
{
	struct hrm_standby_cfg cfg = {
		.standby = standby,
		.grace_ms = GRACE_MS,
		.suppress_when_connected = suppress,
	};

	memset(&r, 0, sizeof(r));
	hrm_standby_init(&r.sb, &cfg, now);
	/* main.c: ant_start() opened the channel. */
	hrm_standby_ch_opened(&r.sb);
}

/* One node tick, as main.c runs it. Returns the actions. */
static uint32_t tick(uint32_t now)
{
	uint32_t act = hrm_standby_step(&r.sb, now);

	if (act & HRM_SB_ENTER) {
		r.enters++;
	}
	if (act & HRM_SB_LEAVE) {
		r.leaves++;
	}
	if (act & HRM_SB_OPEN_ANT) {
		if (!r.refuse_open) {
			hrm_standby_ch_opened(&r.sb);
			r.opens++;
		}
	}
	if (act & HRM_SB_CLOSE_ANT) {
		hrm_standby_ch_closing(&r.sb);
		if (r.refuse_close) {
			hrm_standby_ch_close_refused(&r.sb);
		} else {
			r.closes++;
		}
	}
	return act;
}

/* Ticks every TICK_MS from `from` up to and including `to`. */
static void run(uint32_t from, uint32_t to)
{
	for (uint32_t t = from; (int32_t)(to - t) >= 0; t += TICK_MS) {
		(void)tick(t);
	}
}

ZTEST_SUITE(hrm_standby, NULL, NULL, NULL, NULL, NULL);

ZTEST(hrm_standby, test_worn_node_never_touches_the_channel)
{
	rig_init(true, true, 0u);

	run(0u, 60000u);
	zassert_equal(r.sb.ch, HRM_CH_OPEN);
	zassert_equal(r.opens + r.closes + r.enters + r.leaves, 0u);
	zassert_true(hrm_standby_ticking(&r.sb));
	zassert_true(hrm_standby_want_open(&r.sb));
}

ZTEST(hrm_standby, test_contact_loss_within_grace_keeps_everything_on)
{
	rig_init(true, false, 0u);

	zassert_false(hrm_standby_contact(&r.sb, false, 1000u),
		      "a loss never needs an immediate step");
	run(1000u, 1000u + GRACE_MS - TICK_MS);
	zassert_equal(r.sb.ch, HRM_CH_OPEN,
		      "collectors must see the invalid rate during the grace");
	zassert_false(hrm_standby_asleep(&r.sb));
	zassert_equal(r.enters, 0u);
}

ZTEST(hrm_standby, test_grace_expiry_enters_standby_once_and_closes)
{
	uint32_t act;

	rig_init(true, false, 0u);
	(void)hrm_standby_contact(&r.sb, false, 1000u);

	act = tick(1000u + GRACE_MS);
	zassert_equal(act, HRM_SB_ENTER | HRM_SB_CLOSE_ANT);
	zassert_true(hrm_standby_asleep(&r.sb));
	zassert_equal(r.sb.ch, HRM_CH_CLOSING);

	/* Close in flight: the tick keeps running and asks nothing more. */
	zassert_true(hrm_standby_ticking(&r.sb));
	zassert_equal(tick(1000u + GRACE_MS + TICK_MS), 0u);

	hrm_standby_ch_closed(&r.sb);
	zassert_equal(r.sb.ch, HRM_CH_CLOSED);
	zassert_false(hrm_standby_ticking(&r.sb),
		      "asleep with the channel closed: the tick stops");
	zassert_equal(tick(1000u + GRACE_MS + 2u * TICK_MS), 0u);
	zassert_equal(r.enters, 1u);
	zassert_equal(r.closes, 1u);
}

ZTEST(hrm_standby, test_standby_disabled_never_sleeps)
{
	rig_init(false, false, 0u);
	(void)hrm_standby_contact(&r.sb, false, 1000u);

	run(1000u, 1000u + 10u * GRACE_MS);
	zassert_false(hrm_standby_asleep(&r.sb));
	zassert_equal(r.sb.ch, HRM_CH_OPEN);
	zassert_equal(r.enters + r.closes, 0u);
}

ZTEST(hrm_standby, test_regain_within_grace_restarts_the_grace)
{
	rig_init(true, false, 0u);

	(void)hrm_standby_contact(&r.sb, false, 0u);
	run(0u, GRACE_MS - TICK_MS);
	zassert_false(hrm_standby_contact(&r.sb, true, GRACE_MS - 100u),
		      "a regain while awake needs no immediate step");
	(void)hrm_standby_contact(&r.sb, false, GRACE_MS);

	/* The first loss's deadline passes; the second's has not. */
	run(GRACE_MS, 2u * GRACE_MS - TICK_MS);
	zassert_false(hrm_standby_asleep(&r.sb));
	zassert_equal(tick(2u * GRACE_MS), HRM_SB_ENTER | HRM_SB_CLOSE_ANT);
}

ZTEST(hrm_standby, test_repeated_loss_reports_do_not_restart_the_grace)
{
	rig_init(true, false, 0u);

	(void)hrm_standby_contact(&r.sb, false, 0u);
	(void)hrm_standby_contact(&r.sb, false, 5000u);
	(void)hrm_standby_contact(&r.sb, false, 10000u);
	zassert_equal(tick(GRACE_MS), HRM_SB_ENTER | HRM_SB_CLOSE_ANT);
}

ZTEST(hrm_standby, test_regain_while_asleep_wakes_and_reopens)
{
	uint32_t act;

	rig_init(true, false, 0u);
	(void)hrm_standby_contact(&r.sb, false, 0u);
	(void)tick(GRACE_MS);
	hrm_standby_ch_closed(&r.sb);
	zassert_false(hrm_standby_ticking(&r.sb));

	/* An hour later, worn again: the report asks for a step now. */
	zassert_true(hrm_standby_contact(&r.sb, true, GRACE_MS + 3600000u));
	act = tick(GRACE_MS + 3600000u);
	zassert_equal(act, HRM_SB_LEAVE | HRM_SB_OPEN_ANT);
	zassert_false(hrm_standby_asleep(&r.sb));
	zassert_equal(r.sb.ch, HRM_CH_OPEN);
	zassert_true(hrm_standby_ticking(&r.sb));
	zassert_equal(r.leaves, 1u);

	/* And the next loss gets a full grace again. */
	(void)hrm_standby_contact(&r.sb, false, GRACE_MS + 3700000u);
	run(GRACE_MS + 3700000u, 2u * GRACE_MS + 3700000u - TICK_MS);
	zassert_false(hrm_standby_asleep(&r.sb));
	zassert_equal(tick(2u * GRACE_MS + 3700000u), HRM_SB_ENTER | HRM_SB_CLOSE_ANT);
}

ZTEST(hrm_standby, test_regain_during_the_close_reopens_after_it)
{
	rig_init(true, false, 0u);
	(void)hrm_standby_contact(&r.sb, false, 0u);
	(void)tick(GRACE_MS);
	zassert_equal(r.sb.ch, HRM_CH_CLOSING);

	/* Back on before EVENT_CHANNEL_CLOSED: awake at once, but the open
	 * waits for the close to finish. */
	zassert_true(hrm_standby_contact(&r.sb, true, GRACE_MS + 100u));
	zassert_equal(tick(GRACE_MS + 100u), HRM_SB_LEAVE);
	zassert_equal(r.sb.ch, HRM_CH_CLOSING);
	zassert_true(hrm_standby_ticking(&r.sb));

	hrm_standby_ch_closed(&r.sb);
	zassert_equal(tick(GRACE_MS + 600u), HRM_SB_OPEN_ANT);
	zassert_equal(r.sb.ch, HRM_CH_OPEN);
}

ZTEST(hrm_standby, test_a_refused_close_is_retried_while_asleep)
{
	rig_init(true, false, 0u);
	(void)hrm_standby_contact(&r.sb, false, 0u);

	r.refuse_close = true;
	zassert_equal(tick(GRACE_MS), HRM_SB_ENTER | HRM_SB_CLOSE_ANT);
	zassert_equal(r.sb.ch, HRM_CH_OPEN, "a refused close reverts");
	zassert_true(hrm_standby_ticking(&r.sb),
		     "the tick must keep running to retry it");
	zassert_equal(tick(GRACE_MS + TICK_MS), HRM_SB_CLOSE_ANT,
		      "retried, and ENTER is not repeated");

	r.refuse_close = false;
	zassert_equal(tick(GRACE_MS + 2u * TICK_MS), HRM_SB_CLOSE_ANT);
	zassert_equal(r.sb.ch, HRM_CH_CLOSING);
	zassert_equal(r.enters, 1u);
}

ZTEST(hrm_standby, test_a_refused_open_is_retried)
{
	rig_init(true, false, 0u);
	(void)hrm_standby_contact(&r.sb, false, 0u);
	(void)tick(GRACE_MS);
	hrm_standby_ch_closed(&r.sb);
	(void)hrm_standby_contact(&r.sb, true, GRACE_MS + 1000u);

	r.refuse_open = true;
	zassert_equal(tick(GRACE_MS + 1000u), HRM_SB_LEAVE | HRM_SB_OPEN_ANT);
	zassert_equal(r.sb.ch, HRM_CH_CLOSED);
	zassert_true(hrm_standby_ticking(&r.sb));
	r.refuse_open = false;
	zassert_equal(tick(GRACE_MS + 1500u), HRM_SB_OPEN_ANT);
	zassert_equal(r.sb.ch, HRM_CH_OPEN);
	zassert_equal(r.leaves, 1u);
}

ZTEST(hrm_standby, test_a_stray_closed_event_is_ignored)
{
	rig_init(true, false, 0u);

	hrm_standby_ch_closed(&r.sb);
	zassert_equal(r.sb.ch, HRM_CH_OPEN,
		      "only a close this owner requested ends at CLOSED");
	hrm_standby_ch_opened(&r.sb);
	zassert_equal(r.sb.ch, HRM_CH_OPEN);
}

/* ── The BLE suppression rule, and how it meets standby ─────────────────── */

ZTEST(hrm_standby, test_suppression_closes_while_connected_and_reopens)
{
	rig_init(false, true, 0u);

	hrm_standby_ble(&r.sb, true);
	zassert_equal(tick(500u), HRM_SB_CLOSE_ANT);
	zassert_equal(r.sb.ch, HRM_CH_CLOSING);

	/* The phone leaves before the close completes: no open until it has. */
	hrm_standby_ble(&r.sb, false);
	zassert_equal(tick(1000u), 0u);
	hrm_standby_ch_closed(&r.sb);
	zassert_equal(tick(1500u), HRM_SB_OPEN_ANT);
	zassert_equal(r.sb.ch, HRM_CH_OPEN);
	zassert_true(hrm_standby_ticking(&r.sb),
		     "suppression alone never stops the tick");
}

ZTEST(hrm_standby, test_without_suppression_a_connection_changes_nothing)
{
	rig_init(true, false, 0u);

	hrm_standby_ble(&r.sb, true);
	run(0u, 10000u);
	zassert_equal(r.sb.ch, HRM_CH_OPEN);
	zassert_equal(r.closes, 0u);
}

ZTEST(hrm_standby, test_suppressed_node_still_enters_and_leaves_standby)
{
	rig_init(true, true, 0u);

	/* Connected: ANT+ suppressed and closed. */
	hrm_standby_ble(&r.sb, true);
	(void)tick(0u);
	hrm_standby_ch_closed(&r.sb);
	zassert_equal(r.sb.ch, HRM_CH_CLOSED);

	/* Off the chest: standby still begins (it is what disconnects the
	 * phone), with no channel action - the channel is already closed. */
	(void)hrm_standby_contact(&r.sb, false, 1000u);
	zassert_equal(tick(1000u + GRACE_MS), HRM_SB_ENTER);
	zassert_false(hrm_standby_ticking(&r.sb));

	/* main.c disconnects BLE on ENTER; worn again, no phone yet. */
	hrm_standby_ble(&r.sb, false);
	(void)hrm_standby_contact(&r.sb, true, 100000u);
	zassert_equal(tick(100000u), HRM_SB_LEAVE | HRM_SB_OPEN_ANT);

	/* The phone reconnects: suppression takes over again. */
	hrm_standby_ble(&r.sb, true);
	zassert_equal(tick(100500u), HRM_SB_CLOSE_ANT);
	zassert_false(hrm_standby_asleep(&r.sb));
}

ZTEST(hrm_standby, test_ble_state_is_ignored_while_asleep)
{
	rig_init(true, true, 0u);
	(void)hrm_standby_contact(&r.sb, false, 0u);
	(void)tick(GRACE_MS);
	hrm_standby_ch_closed(&r.sb);

	hrm_standby_ble(&r.sb, false);
	zassert_false(hrm_standby_want_open(&r.sb),
		      "asleep: no reason to be open, whatever BLE says");
	zassert_equal(tick(GRACE_MS + 1000u), 0u);
}

/* ── Cumulative operating time (page 1): awake time only ─────────────────── */

ZTEST(hrm_standby, test_operating_time_is_uptime_without_standby)
{
	/* Initialised 2.3 s after boot: the boot counts. */
	rig_init(true, false, 2300u);

	zassert_equal(hrm_standby_operating_s(&r.sb, 2300u), 2u);
	run(2300u, 2300u + 600000u);
	zassert_equal(hrm_standby_operating_s(&r.sb, 2300u + 600000u), 602u);
	/* Between ticks it still advances. */
	zassert_equal(hrm_standby_operating_s(&r.sb, 2300u + 600000u + 400u), 602u);
	zassert_equal(hrm_standby_operating_s(&r.sb, 2300u + 600000u + 700u), 603u);
}

ZTEST(hrm_standby, test_operating_time_excludes_standby)
{
	uint32_t asleep_at = 10000u + GRACE_MS;
	uint32_t wake_at = asleep_at + 7200000u; /* two hours off the chest */

	rig_init(true, false, 0u);
	run(0u, 10000u - TICK_MS);
	(void)hrm_standby_contact(&r.sb, false, 10000u);
	run(10000u, asleep_at);
	zassert_true(hrm_standby_asleep(&r.sb));
	hrm_standby_ch_closed(&r.sb);
	zassert_equal(hrm_standby_operating_s(&r.sb, asleep_at), 25u,
		      "the grace is awake time");
	zassert_equal(hrm_standby_operating_s(&r.sb, wake_at), 25u,
		      "standby adds nothing");

	(void)hrm_standby_contact(&r.sb, true, wake_at);
	run(wake_at, wake_at + 60000u);
	zassert_equal(hrm_standby_operating_s(&r.sb, wake_at + 60000u), 85u);
}

ZTEST(hrm_standby, test_operating_time_survives_a_standby_past_the_ms_wrap)
{
	/* Asleep across the uint32 ms wrap (49.7 days on a shelf). */
	uint32_t asleep_at = 0xFFF00000u;
	uint32_t wake_at = asleep_at + 0x00200000u; /* wrapped */
	uint32_t before;

	rig_init(true, false, asleep_at - GRACE_MS - 5000u);
	before = hrm_standby_operating_s(&r.sb, asleep_at - GRACE_MS - 5000u);
	run(asleep_at - GRACE_MS - 5000u, asleep_at - GRACE_MS - TICK_MS);
	(void)hrm_standby_contact(&r.sb, false, asleep_at - GRACE_MS);
	run(asleep_at - GRACE_MS, asleep_at);
	zassert_true(hrm_standby_asleep(&r.sb));
	hrm_standby_ch_closed(&r.sb);

	zassert_true(hrm_standby_contact(&r.sb, true, wake_at));
	(void)tick(wake_at);
	zassert_false(hrm_standby_asleep(&r.sb));
	run(wake_at + TICK_MS, wake_at + 10000u);
	zassert_equal(hrm_standby_operating_s(&r.sb, wake_at + 10000u) - before,
		      5u + GRACE_MS / 1000u + 10u);
}

ZTEST(hrm_standby, test_grace_is_wrap_safe)
{
	uint32_t lost = 0xFFFFF000u;

	rig_init(true, false, lost - 1000u);
	(void)hrm_standby_contact(&r.sb, false, lost);
	run(lost, lost + GRACE_MS - TICK_MS); /* crosses the wrap */
	zassert_false(hrm_standby_asleep(&r.sb));
	zassert_equal(tick(lost + GRACE_MS), HRM_SB_ENTER | HRM_SB_CLOSE_ANT);
}

ZTEST(hrm_standby, test_a_late_tick_enters_on_the_next_tick_not_never)
{
	rig_init(true, false, 0u);
	(void)hrm_standby_contact(&r.sb, false, 0u);

	/* The workqueue stalled across the deadline. */
	(void)tick(1000u);
	zassert_equal(tick(GRACE_MS + 4321u), HRM_SB_ENTER | HRM_SB_CLOSE_ANT);
	zassert_equal(hrm_standby_operating_s(&r.sb, GRACE_MS + 4321u),
		      (GRACE_MS + 4321u) / 1000u,
		      "a late tick costs no operating time");
}
