/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The bridge's RadiANT fan sink (radiant_fan_sink.c) against a real fan:
 * radiant_act_fan.c on radiant_act_core.c, commanded through
 * radiant_act_controller.c, the frames carried by a simulated channel that a
 * test can cut in either direction, and the sink fed by the sample bus.
 *
 * - the rule's command bytes: Request Control, then SET_SPEED (MOVE_TO
 *   0x28) with the command reason 0x25, on the head-unit slot, once;
 * - the rate limit and "only on a change";
 * - the fan's own controls: page 1's override stops the sink, and a
 *   SET_SPEED answered *blocked: overridden* is not repeated until the
 *   override ends (future-components 12.3, 10 minutes);
 * - stop after T: STOP once, T after the last strap stopped being worn
 *   (12.6), and never for a fan the sink did not drive;
 * - the fan link: retransmits end at 2.52 s, nothing is sent to a lost
 *   fan, and a fan heard again (or restarted) gets its target once more;
 * - end to end from heart-rate samples through radiant_rules.c.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_controller.h>
#include <radiant/radiant_act_fan.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_fan_sink.h>
#include <radiant/radiant_profile_actuator.h>
#include <radiant/radiant_rules.h>
#include "../../rx_sweep.h"

#define PERIOD_MS 250   /* the fan: 8192 counts, 4 Hz */
#define CORE_STEP 50
#define LOG_MAX   256

static const uint8_t K_SLOT[16] = {
	0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE,
	0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF,
};

struct sent {
	struct radiant_act_cmd_head h;
	uint8_t body[8];
	bool reached;            /* delivered to the fan */
};

struct fx {
	struct radiant_act_core core;
	struct radiant_act_fan fan;
	struct radiant_act_fan_config fc;
	struct radiant_act_config cfg;
	struct radiant_act_ctl ctl;
	int slot;
	int64_t now;
	uint32_t rng;
	bool up_to_fan;          /* bridge -> fan */
	bool up_to_bridge;       /* fan -> bridge */
	bool drop_page1;         /* fan -> bridge: page 1 lost */
	/* fan -> bridge: a page 1 showing *at fallback* lost (bench 2026-12-21,
	 * B5: none ever reached the bridge) */
	bool hide_fallback;
	int drop_queries;        /* bridge -> fan: the next this many Query bursts lost */
	/* bridge -> fan: every burst younger than 1.5 s lost, so only a
	 * command's copy at 2 s arrives (bench 2026-12-21, B5 b5_s1d: 44 % of
	 * the bridge's bursts broken) */
	bool late_only;
	bool drop_tagged;        /* fan -> bridge: every tagged answer lost */
	/* The air of one channel: a burst handed to the radio goes in the next
	 * window, one a window, and a burst of ours in a window where the fan
	 * sends a tagged answer (two packets) breaks both (bench 2026-12-21). */
	bool air_model;
	uint8_t air[8][24];
	int nair;
	int broken;              /* bursts and answers lost to a collision */
	struct sent log[LOG_MAX];
	int nlog;
	int persists;
	uint32_t beats;
};

static struct fx fx;

static uint32_t rnd(void *user, uint8_t bits)
{
	struct fx *f = user;

	f->rng ^= f->rng << 13;
	f->rng ^= f->rng >> 17;
	f->rng ^= f->rng << 5;
	return bits >= 32 ? f->rng : (f->rng & ((1u << bits) - 1u));
}

static const struct radiant_act_io IO = { .user = &fx, .random = rnd };

static int persist(void *user, uint32_t end)
{
	struct fx *f = user;

	(void)end;
	f->persists++;
	return 0;
}

static const struct radiant_act_ctl_io CTL_IO = {
	.user = &fx, .persist = persist,
};

static void send(void *user, const uint8_t burst[24])
{
	struct fx *f = user;
	struct sent *s;

	zassert_true(f->nlog < LOG_MAX, "more bursts than the log holds");
	s = &f->log[f->nlog++];
	zassert_ok(radiant_act_cmd_decode(burst, 24, &s->h));
	memcpy(s->body, &burst[8], 8);
	s->reached = f->up_to_fan;
	if (s->body[0] == RADIANT_ACT_OP_QUERY && f->drop_queries > 0) {
		f->drop_queries--;
		s->reached = false;
		return;
	}
	if (f->late_only && s->h.age < 150u) {
		s->reached = false;
		return;
	}
	if (f->air_model) {
		zassert_true(f->nair < (int)ARRAY_SIZE(f->air), "air queue full");
		memcpy(f->air[f->nair++], burst, 24);
		return;
	}
	if (f->up_to_fan) {
		(void)radiant_act_radiant_receive(&f->core, f->now, burst, 24);
	}
}

static const struct radiant_fan_sink_io SINK_IO = { .user = &fx, .send = send };

/* The reference fan of 12.12: three speeds, open loop, mains. */
static void start_fan(bool safe_after_t)
{
	memset(&fx, 0, sizeof(fx));
	fx.rng = 0x13572468u;
	fx.now = 1000;
	fx.up_to_fan = true;
	fx.up_to_bridge = true;
	radiant_act_fan_config_defaults(&fx.fc);
	fx.fc.steps = 3;
	fx.fc.feedback = RADIANT_ACT_FAN_FEEDBACK_NONE;
	fx.fc.oscillation = false;
	radiant_act_config_defaults(&fx.cfg, RADIANT_ACT_KIND_FAN);
	radiant_act_fan_configure(&fx.fc, &fx.cfg);
	if (safe_after_t) {
		fx.cfg.comm_loss = RADIANT_ACT_COMM_SAFE_AFTER_T;
		fx.cfg.comm_loss_t_s = 30;
	}
	radiant_act_fan_init(&fx.fan, &fx.fc);
	zassert_ok(radiant_act_core_init(&fx.core, &fx.cfg, &radiant_act_fan_ops,
					 &fx.fan, &IO, fx.now));

	radiant_bridge_reset();
	radiant_rules_reset();
	radiant_fan_sink_reset();

	/* The bridge's slot, paired by the application with the head-unit
	 * role (section 8.4a). */
	fx.slot = radiant_act_pair_radiant(&fx.core, fx.now, K_SLOT,
					   RADIANT_ACT_ROUTE_APP,
					   RADIANT_ACT_ROLE_HEAD_UNIT, false);
	zassert_true(fx.slot >= 0, "pair_radiant %d", fx.slot);
	radiant_act_ctl_init(&fx.ctl, K_SLOT, (uint8_t)fx.slot,
			     fx.core.device_type, fx.cfg.devnum, 0, &CTL_IO);
	radiant_fan_sink_attach_ctl(&fx.ctl, &SINK_IO);
}

/* One fan period: the fan's message (heard by the bridge if the channel
 * carries it), the bus drained, the sink run, the fan's clock moved. */
static void period(void)
{
	struct radiant_act_tx tx;
	uint8_t buf[16];
	int64_t end = fx.now + PERIOD_MS;
	bool collide;

	radiant_act_radiant_message(&fx.core, fx.now, &tx);
	collide = fx.air_model && fx.nair > 0 && tx.npackets == 2;
	if (collide) {
		fx.broken += 2;
	}
	if (tx.npackets > 0 && fx.up_to_bridge && !collide &&
	    !(fx.drop_tagged && tx.npackets == 2) &&
	    !(fx.drop_page1 && tx.packets[0][0] == RADIANT_ACT_PAGE_STATE) &&
	    !(fx.hide_fallback && tx.packets[0][0] == RADIANT_ACT_PAGE_STATE &&
	      (tx.packets[0][4] & 0x20u) != 0u)) {
		memcpy(buf, tx.packets[0], 8);
		if (tx.npackets == 2) {
			memcpy(&buf[8], tx.packets[1], 8);
		}
		(void)radiant_fan_sink_heard(fx.now, buf, 8u * tx.npackets,
					     NULL);
	}
	if (fx.air_model && fx.nair > 0) {
		/* the oldest burst handed to the radio, in this window */
		if (!collide && fx.up_to_fan) {
			(void)radiant_act_radiant_receive(&fx.core, fx.now,
							  fx.air[0], 24);
		}
		fx.nair--;
		memmove(fx.air[0], fx.air[1], (size_t)fx.nair * 24u);
	}
	(void)radiant_bridge_drain();
	radiant_fan_sink_run(fx.now);
	while (fx.now < end) {
		fx.now += CORE_STEP;
		radiant_act_advance(&fx.core, fx.now);
	}
}

static void run_ms(int64_t ms)
{
	int64_t end = fx.now + ms;

	while (fx.now < end) {
		period();
	}
}

/* A derived rule output, as radiant_rules.c posts it. */
static void derived(uint32_t source, uint8_t field_id, bool on)
{
	struct radiant_sample s = {
		.source = source,
		.field_id = field_id,
		.field_type = RADIANT_FIELD_OCCUPANCY,
		.flags = RADIANT_SAMPLE_DERIVED,
		.raw = on ? 1 : 0,
		.t_us = (uint64_t)fx.now * 1000u,
	};

	radiant_bridge_post(&s);
}

static void rider(uint32_t source, uint8_t level)
{
	derived(source, RADIANT_RULE_FIELD_WORN, level != RADIANT_FAN_LEVEL_NONE);
	derived(source, RADIANT_RULE_FIELD_AT_REST, level == RADIANT_FAN_LEVEL_REST);
	derived(source, RADIANT_RULE_FIELD_ZONE2, level == RADIANT_FAN_LEVEL_ZONE2 ||
						  level == RADIANT_FAN_LEVEL_ZONE3);
	derived(source, RADIANT_RULE_FIELD_ZONE3, level == RADIANT_FAN_LEVEL_ZONE3);
}

static struct radiant_fan_sink_status status(void)
{
	struct radiant_fan_sink_status st;

	radiant_fan_sink_status_now(&st);
	return st;
}

static int count_op(uint8_t op)
{
	int n = 0;

	for (int i = 0; i < fx.nlog; i++) {
		n += fx.log[i].body[0] == op;
	}
	return n;
}

/* The distinct commands of opcode `op` (-1: any but a Query; a retransmit
 * repeats a counter). The keep-alive's queries (page 49 subpage 1) are
 * counted apart, by count_op(). */
static int distinct_op(int op)
{
	int n = 0;

	for (int i = 0; i < fx.nlog; i++) {
		bool seen = false;

		if (op < 0 ? fx.log[i].body[0] == RADIANT_ACT_OP_QUERY
			   : fx.log[i].body[0] != (uint8_t)op) {
			continue;
		}
		for (int j = 0; j < i; j++) {
			seen = seen || fx.log[j].h.counter == fx.log[i].h.counter;
		}
		n += !seen;
	}
	return n;
}

static int distinct(void)
{
	return distinct_op(-1);
}

static const struct sent *last_of(uint8_t op)
{
	for (int i = fx.nlog - 1; i >= 0; i--) {
		if (fx.log[i].body[0] == op) {
			return &fx.log[i];
		}
	}
	return NULL;
}

static const struct sent *first_of(uint8_t op)
{
	for (int i = 0; i < fx.nlog; i++) {
		if (fx.log[i].body[0] == op) {
			return &fx.log[i];
		}
	}
	return NULL;
}

static void expect_speed_cmd(const struct sent *s, uint8_t pct)
{
	zassert_not_null(s);
	zassert_equal(s->body[0], RADIANT_ACT_OP_MOVE_TO);
	zassert_equal(s->body[1], pct, "speed %u, want %u", s->body[1], pct);
	zassert_equal(s->body[2], RADIANT_FAN_REASON_PHYSIOLOGY);
	zassert_equal(s->body[3], 0xFF, "padding");
}

static void before(void *f)
{
	(void)f;
	start_fan(false);
}

ZTEST_SUITE(fan_sink, NULL, NULL, before, NULL, NULL);

/* No strap: nothing is sent, not even Request Control, and no STOP ever
 * reaches a fan the sink never drove. */
ZTEST(fan_sink, test_idle_sends_nothing)
{
	run_ms(5 * 60 * 1000);
	zassert_equal(fx.nlog, 0, "%d bursts", fx.nlog);
	zassert_true(status().fan_heard);
	zassert_true(fx.ctl.have_session);
}

ZTEST(fan_sink, test_rule_to_command_bytes)
{
	const struct sent *rc;
	const struct sent *mv;
	struct radiant_act_fan_page1 p1;

	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(3000);

	/* Request Control first in the session (15.1): no description, no
	 * battery. */
	rc = &fx.log[0];
	zassert_equal(rc->body[0], RADIANT_ACT_OP_REQUEST_CONTROL);
	zassert_equal(rc->body[1], 0xFF);
	zassert_equal(rc->body[2], 0xFD);
	zassert_equal(rc->body[3], 0xFF);
	/* page 32's head: the head-unit slot, the session's low byte */
	zassert_equal(rc->h.slot, (uint8_t)fx.slot);
	zassert_equal(rc->h.session_check, (uint8_t)(fx.core.session_id & 0xFFu));

	mv = last_of(RADIANT_ACT_OP_MOVE_TO);
	expect_speed_cmd(mv, 60);
	zassert_equal(mv->h.slot, (uint8_t)fx.slot);
	zassert_true(mv->h.counter > rc->h.counter);
	zassert_equal(distinct(), 2, "RC and one SET_SPEED, %d", distinct());

	/* the fan rounded 60 % up to step 2 of 3 (12.3) and took it from the
	 * head unit's slot, with the reason class "external automation" */
	zassert_equal(fx.fan.requested, 66);
	zassert_equal(status().sent, 60);
	zassert_true(status().controlling);
	zassert_true(status().last_state <= RADIANT_ACT_COMPLETED,
		     "state %u", status().last_state);
	run_ms(5000);
	radiant_act_fan_page1_now(&fx.core, &p1);
	zassert_equal(p1.speed, 66);
	zassert_false(p1.override);

	/* nothing more while the target holds: no per-sample resend */
	{
		int n = fx.nlog;

		for (int i = 0; i < 20; i++) {
			rider(0, RADIANT_FAN_LEVEL_ZONE2);
			run_ms(1000);
		}
		zassert_equal(fx.nlog, n, "resent an unchanged target");
	}
}

ZTEST(fan_sink, test_procedure_carries_reason_class)
{
	uint8_t state;
	uint8_t slot;
	int found = 0;

	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(500);
	/* page 33 of the fan's last procedure: class 2 (external automation) */
	for (size_t i = 0; i < ARRAY_SIZE(fx.core.procs); i++) {
		const struct radiant_act_proc *p = &fx.core.procs[i];

		if (p->used && p->opcode == RADIANT_ACT_OP_MOVE_TO &&
		    p->slot == (uint8_t)fx.slot) {
			zassert_equal(p->reason_class, 2u);
			zassert_equal(p->f.reason, RADIANT_FAN_REASON_PHYSIOLOGY);
			found++;
		}
	}
	zassert_true(found > 0, "no SET_SPEED procedure at the fan");
	radiant_act_last(&fx.core, &state, &slot);
	zassert_equal(slot, (uint8_t)fx.slot);
	zassert_equal(fx.fan.requested, 100);
}

ZTEST(fan_sink, test_levels_map_to_speeds)
{
	static const struct {
		uint8_t level;
		uint8_t pct;
		uint8_t fan; /* after rounding on three speeds */
	} rows[] = {
		{ RADIANT_FAN_LEVEL_EASY, 30, 33 },
		{ RADIANT_FAN_LEVEL_ZONE2, 60, 66 },
		{ RADIANT_FAN_LEVEL_ZONE3, 100, 100 },
		{ RADIANT_FAN_LEVEL_REST, 0, 0 },
	};

	run_ms(1000);
	for (size_t i = 0; i < ARRAY_SIZE(rows); i++) {
		rider(0, rows[i].level);
		run_ms(11000);
		expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), rows[i].pct);
		zassert_equal(fx.fan.requested, rows[i].fan, "row %u", i);
	}
	zassert_equal(count_op(RADIANT_ACT_OP_STOP), 0);
}

/* The highest level over every bound strap drives the fan. */
ZTEST(fan_sink, test_highest_source_wins)
{
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_EASY);
	rider(3, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(2000);
	expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), 100);
	zassert_equal(radiant_fan_sink_input_level(), RADIANT_FAN_LEVEL_ZONE3);
	rider(3, RADIANT_FAN_LEVEL_NONE);
	run_ms(11000);
	expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), 30);
}

ZTEST(fan_sink, test_rate_limit_sends_newest_once)
{
	int64_t t0;
	int before_n;

	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_EASY);
	run_ms(1000);
	expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), 30);
	t0 = fx.now;
	before_n = distinct();

	/* three changes inside the 10 s interval */
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(3000);
	rider(0, RADIANT_FAN_LEVEL_REST);
	run_ms(3000);
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(2000);
	zassert_equal(distinct(), before_n, "sent inside the interval");

	/* when it ends: the newest target, once */
	while (fx.now - t0 < 10000 + PERIOD_MS) {
		period();
	}
	zassert_equal(distinct(), before_n + 1);
	expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), 100);
	run_ms(30000);
	zassert_equal(distinct(), before_n + 1, "repeated");
	zassert_equal(fx.fan.requested, 100);
}

/* 12.3: the fan's own controls override a head unit. Page 1 shows it, and
 * the sink sends nothing until the 10 minute override ends; then the
 * target it holds now, once. */
ZTEST(fan_sink, test_override_from_page1_waits_out_timeout)
{
	int n;

	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(2000);
	zassert_equal(fx.fan.requested, 66);

	(void)radiant_act_fan_local_speed(&fx.core, fx.now, 33);
	/* the superseded answer and the override event go first; page 1
	 * follows within a few messages */
	run_ms(4000);
	zassert_true(radiant_act_override_active(&fx.core));
	zassert_true(status().overridden);
	n = fx.nlog;

	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(9 * 60 * 1000);
	zassert_equal(fx.nlog, n, "sent during the override");
	zassert_equal(fx.fan.requested, 33, "the rider's speed held");

	run_ms(70 * 1000); /* past 600 s */
	zassert_false(radiant_act_override_active(&fx.core));
	zassert_false(status().overridden);
	expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), 100);
	zassert_equal(fx.fan.requested, 100);
	zassert_equal(distinct(), 3, "RC, 60, then 100 once: %d", distinct());
}

/* Without page 1 the sink learns of the override from its result:
 * *blocked: overridden*, not repeated. */
ZTEST(fan_sink, test_blocked_overridden_not_repeated)
{
	struct radiant_fan_sink_status st;
	int n;

	fx.drop_page1 = true;
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(2000);
	(void)radiant_act_fan_local_speed(&fx.core, fx.now, 100);
	run_ms(11000);

	rider(0, RADIANT_FAN_LEVEL_EASY);
	run_ms(2000);
	st = status();
	zassert_equal(st.last_opcode, RADIANT_ACT_OP_MOVE_TO);
	zassert_equal(st.last_state, RADIANT_ACT_BLOCKED);
	zassert_equal(st.last_reason, RADIANT_ACT_R_OVERRIDDEN);
	zassert_true(st.overridden);
	expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), 30);
	n = distinct();

	/* more changes: still nothing while it waits */
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(60 * 1000);
	rider(0, RADIANT_FAN_LEVEL_REST);
	run_ms(5 * 60 * 1000);
	zassert_equal(distinct(), n, "repeated a blocked command");
	zassert_equal(fx.fan.requested, 100, "the rider's speed held");

	/* RADIANT_FAN_SINK_OVERRIDE_RETRY_MS after the refusal: once more,
	 * and the fan (its 600 s override over) takes it */
	run_ms(RADIANT_FAN_SINK_OVERRIDE_RETRY_MS - 6 * 60 * 1000 + 1000);
	zassert_equal(distinct(), n + 1);
	expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), 0);
	zassert_equal(fx.fan.requested, 0);
	zassert_false(status().overridden);
}

/* 12.6: the strap goes (off the air: radiant_rules.c clears Worn at once),
 * and T later the sink sends STOP, once. */
ZTEST(fan_sink, test_stop_after_t_once)
{
	const struct sent *stop;
	int64_t gone;
	int n;

	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(2000);
	zassert_equal(fx.fan.requested, 100);

	rider(0, RADIANT_FAN_LEVEL_NONE);
	gone = fx.now;
	while (fx.now - gone < 59000) {
		period();
	}
	zassert_equal(count_op(RADIANT_ACT_OP_STOP), 0, "STOP before T");
	run_ms(2000);
	stop = last_of(RADIANT_ACT_OP_STOP);
	zassert_not_null(stop);
	zassert_equal(stop->body[1], RADIANT_FAN_REASON_OTHER);
	zassert_equal(stop->body[2], 0xFF);
	zassert_equal(fx.fan.requested, 0);
	n = distinct();
	run_ms(10 * 60 * 1000);
	zassert_equal(distinct(), n, "more after the STOP");
	zassert_equal(count_op(RADIANT_ACT_OP_STOP), 1);

	/* a rider again: the fan starts again */
	rider(0, RADIANT_FAN_LEVEL_EASY);
	run_ms(1000);
	expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), 30);
	zassert_equal(fx.fan.requested, 33);
}

/* A strap back inside T: no STOP. */
ZTEST(fan_sink, test_rider_back_before_t_no_stop)
{
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(2000);
	rider(0, RADIANT_FAN_LEVEL_NONE);
	run_ms(40000);
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(5 * 60 * 1000);
	zassert_equal(count_op(RADIANT_ACT_OP_STOP), 0);
	zassert_equal(fx.fan.requested, 66);
	zassert_equal(distinct(), 2, "%d", distinct());
}

/* STOP goes through an override (12.5: always obeyed): the rider left. */
ZTEST(fan_sink, test_stop_after_t_during_override)
{
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(2000);
	(void)radiant_act_fan_local_speed(&fx.core, fx.now, 100);
	run_ms(4000);
	zassert_true(status().overridden);
	rider(0, RADIANT_FAN_LEVEL_NONE);
	run_ms(62000);
	zassert_equal(count_op(RADIANT_ACT_OP_STOP), 1);
	zassert_equal(fx.fan.requested, 0);
}

/* The fan link fails both ways: retransmits stop at 2.52 s, nothing goes to
 * a lost fan, and once heard again it gets the current target. */
ZTEST(fan_sink, test_fan_link_loss_and_return)
{
	int n;

	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(2000);
	zassert_equal(fx.fan.requested, 66);
	run_ms(10000);

	fx.up_to_fan = false;
	fx.up_to_bridge = false;
	n = fx.nlog;
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(60000);
	/* one command, retransmitted each period until the controller gave
	 * it up at 2.52 s; then nothing to a lost fan */
	zassert_equal(distinct(), 3);
	zassert_true(fx.nlog - n <= 12, "%d bursts while down", fx.nlog - n);
	zassert_false(status().fan_heard);
	n = fx.nlog;
	run_ms(5 * 60 * 1000);
	zassert_equal(fx.nlog, n, "sent to a lost fan");

	fx.up_to_fan = true;
	fx.up_to_bridge = true;
	run_ms(3000);
	zassert_true(status().fan_heard);
	expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), 100);
	zassert_equal(fx.fan.requested, 100);
}

/* The fan restarts (a new session id): Request Control again, and the
 * target again. */
ZTEST(fan_sink, test_fan_restart_takes_control_again)
{
	uint32_t sid;

	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(12000);
	sid = fx.core.session_id;
	radiant_act_power_loss(&fx.core, fx.now, 0);
	zassert_not_equal(fx.core.session_id, sid);
	run_ms(12000);
	zassert_equal(count_op(RADIANT_ACT_OP_REQUEST_CONTROL), 2);
	zassert_equal(fx.ctl.session_id, fx.core.session_id);
	/* RC, 60, RC, 60: the target again in the new session */
	zassert_equal(distinct(), 4, "%d", distinct());
	expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), 60);
	zassert_equal(last_of(RADIANT_ACT_OP_MOVE_TO)->h.session_check,
		      (uint8_t)(fx.core.session_id & 0xFFu));
	zassert_equal(fx.fan.requested, 66);
}

/* A fan declaring *safe position after T* (12.6) stops itself when the
 * bridge goes quiet. Back on the air, the sink sees page 1's fallback bit
 * and sends its target once - not on every page. */
ZTEST(fan_sink, test_fan_fallback_stop_then_target_again)
{
	struct radiant_act_fan_page1 p1;
	int n;

	start_fan(true);
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(2000);
	zassert_equal(fx.fan.requested, 66);

	fx.up_to_fan = false;
	fx.up_to_bridge = false;
	run_ms(40000);
	radiant_act_fan_page1_now(&fx.core, &p1);
	zassert_true(p1.at_fallback);
	zassert_equal(fx.fan.requested, 0);

	fx.up_to_fan = true;
	fx.up_to_bridge = true;
	run_ms(15000);
	zassert_equal(fx.fan.requested, 66);
	n = distinct();
	run_ms(5 * 60 * 1000);
	zassert_equal(distinct(), n, "re-sent on every fallback page");
}

/* A refusal other than an override is not repeated for the same target.
 * The fan's fault blocks the increase (degraded mode refuses motion it
 * cannot complete safely, actuator section 9). */
ZTEST(fan_sink, test_other_refusal_not_repeated)
{
	const struct radiant_act_fault f = {
		.severity = 2, .part = 3, .failure = 1,
	};
	int n;

	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_EASY);
	run_ms(2000);
	radiant_act_raise_fault(&fx.core, &f, true);
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(12000);
	zassert_true(radiant_act_state_terminal(status().last_state));
	zassert_not_equal(status().last_state, RADIANT_ACT_COMPLETED);
	zassert_equal(status().sent, -1);
	n = distinct();
	run_ms(5 * 60 * 1000);
	zassert_equal(distinct(), n, "repeated a refused target");
	/* a new target is tried */
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(1000);
	zassert_equal(distinct(), n + 1);
}

/* ── End to end: heart-rate samples through radiant_rules.c ──────────── */

/* One heart-rate message at 4 Hz: the beat count advances once a second
 * and the computed bpm, as radiant_hr_adapter.c posts them. */
static void hr_message(uint8_t bpm, bool stale)
{
	struct radiant_sample beat = {
		.source = 2,
		.field_id = 1,
		.field_type = RADIANT_FIELD_EVENT_COUNT,
		.flags = RADIANT_SAMPLE_ACCUMULATING |
			 (stale ? RADIANT_SAMPLE_STALE : 0u),
		.raw = fx.beats,
		.t_us = (uint64_t)fx.now * 1000u,
	};
	struct radiant_sample hr = {
		.source = 2,
		.field_id = 0,
		.field_type = RADIANT_FIELD_HEART_RATE,
		.raw = bpm,
		.t_us = (uint64_t)fx.now * 1000u,
	};

	if ((fx.now / PERIOD_MS) % 4 == 0) {
		fx.beats++;
	}
	beat.raw = fx.beats;
	radiant_bridge_post(&beat);
	if (!stale) {
		radiant_bridge_post(&hr);
	}
}

static void ride_ms(int64_t ms, uint8_t bpm)
{
	int64_t end = fx.now + ms;

	while (fx.now < end) {
		hr_message(bpm, false);
		period();
	}
}

ZTEST(fan_sink, test_end_to_end_heart_rate_to_fan)
{
	struct radiant_act_fan_page1 p1;

	run_ms(1000);
	/* 140 bpm: zone 2 with the default prior (>= 134, < 146). Worn
	 * asserts 2 s into the beats and Zone 2 3 s later, so the fan is
	 * sent "worn, below zone 2" first and zone 2 when the 10 s interval
	 * ends. */
	ride_ms(15000, 140);
	zassert_equal(radiant_fan_sink_input_level(), RADIANT_FAN_LEVEL_ZONE2);
	expect_speed_cmd(first_of(RADIANT_ACT_OP_MOVE_TO), 30);
	expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), 60);
	zassert_equal(fx.fan.requested, 66);

	/* 150 bpm: zone 3 */
	ride_ms(15000, 150);
	expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), 100);
	radiant_act_fan_page1_now(&fx.core, &p1);
	zassert_equal(p1.requested, 100);
	zassert_equal(p1.speed, 100);

	/* the strap goes off the air: liveness marks it STALE, Worn clears
	 * at once, and T later the fan stops */
	hr_message(0, true);
	period();
	zassert_equal(radiant_fan_sink_input_level(), RADIANT_FAN_LEVEL_NONE);
	run_ms(70000);
	zassert_equal(count_op(RADIANT_ACT_OP_STOP), 1);
	radiant_act_fan_page1_now(&fx.core, &p1);
	zassert_equal(p1.requested, 0);
	zassert_equal(p1.speed, 0);
	zassert_equal(distinct(), 5, "RC, 30, 60, 100, STOP: %d", distinct());
}

/* The application's counter-block hook still runs with its own user
 * pointer while the sink holds the controller's io. */
ZTEST(fan_sink, test_persist_hook_kept)
{
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_EASY);
	run_ms(2000);
	zassert_true(fx.persists >= 1);
	radiant_fan_sink_detach_ctl();
	zassert_equal(fx.ctl.io.user, (void *)&fx);
	zassert_equal(fx.ctl.io.persist, persist);
}

/* A STOP the fan never answered is still owed: sent again once the hold
 * after the give-up ends and the fan can hear the bridge again. */
ZTEST(fan_sink, test_stop_given_up_is_sent_again)
{
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(2000);
	rider(0, RADIANT_FAN_LEVEL_NONE);
	run_ms(55000);
	fx.up_to_fan = false;      /* the fan is heard but does not hear */
	run_ms(8000);
	zassert_equal(count_op(RADIANT_ACT_OP_STOP) > 0, true);
	zassert_equal(fx.fan.requested, 66, "the STOP reached the fan");
	fx.up_to_fan = true;
	run_ms(30000);
	zassert_equal(fx.fan.requested, 0);
	zassert_false(status().fan_heard == false);
	zassert_equal(status().last_opcode, RADIANT_ACT_OP_STOP);
}

/* Refused as overridden while page 1 still shows the override past the
 * sink's own retry time (an override renewed at the fan): no retry. */
ZTEST(fan_sink, test_no_retry_while_page1_shows_override)
{
	int n;

	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(2000);
	(void)radiant_act_fan_local_speed(&fx.core, fx.now, 100);
	run_ms(4000);
	zassert_true(status().overridden);
	n = distinct();
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	/* the rider presses the fan's button every 5 minutes: renewed */
	for (int i = 0; i < 4; i++) {
		run_ms(5 * 60 * 1000);
		(void)radiant_act_fan_local_speed(&fx.core, fx.now, 100);
	}
	zassert_equal(distinct(), n, "sent during a renewed override");
	zassert_true(status().overridden);
}

/* ── Owner rulings and review fixes of 2026-12-19 ───────────────────────── */

/* The controller's procedure of `counter`, for a result the test sets (an
 * answer the real fan cannot be made to give). */
static struct radiant_act_ctl_proc *ctl_proc(uint32_t counter)
{
	for (size_t i = 0; i < RADIANT_ACT_CTL_PROCS; i++) {
		if (fx.ctl.procs[i].used && fx.ctl.procs[i].counter == counter) {
			return &fx.ctl.procs[i];
		}
	}
	return NULL;
}

static void answer(uint32_t counter, uint8_t state, uint8_t reason)
{
	struct radiant_act_ctl_proc *p = ctl_proc(counter);

	zassert_not_null(p, "no procedure %u", counter);
	p->has_result = true;
	p->state = state;
	p->reason = reason;
}

/* A page 1 of the fan heard by the sink, with `seq` and the override bit. */
static void inject_page1(uint8_t seq, bool override)
{
	struct radiant_act_fan_page1 p1;
	uint8_t page[8];

	radiant_act_fan_page1_now(&fx.core, &p1);
	p1.seq = seq & 0x0Fu;
	p1.override = override;
	radiant_act_fan_page1_encode(&p1, page);
	(void)radiant_fan_sink_heard(fx.now, page, 8, NULL);
}

/* Ruling 3: a head unit keeps the fan's communication-loss timer alive. A fan
 * declaring *safe position after T* (30 s) driven only by the bridge stays at
 * its zone speed for minutes: the sink keeps it alive with page 49 subpage 1
 * queries while nothing else goes out (whose answers teach it the policy). */
ZTEST(fan_sink, test_keepalive_holds_zone_speed_past_comm_loss)
{
	struct radiant_act_fan_page1 p1;
	int moves;

	start_fan(true);
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(3000);
	zassert_equal(fx.fan.requested, 66);
	moves = count_op(RADIANT_ACT_OP_MOVE_TO);
	run_ms(5 * 60 * 1000);
	radiant_act_fan_page1_now(&fx.core, &p1);
	zassert_false(p1.at_fallback, "fell back with the bridge driving it");
	zassert_false(fx.core.at_fallback);
	zassert_equal(fx.fan.requested, 66);
	zassert_equal(count_op(RADIANT_ACT_OP_MOVE_TO), moves,
		      "kept alive by resending the speed");
	/* every T/6 = 5 s */
	zassert_true(status().keepalives >= 50, "%u keep-alives",
		     status().keepalives);
	zassert_true(count_op(RADIANT_ACT_OP_QUERY) <= 70, "%d queries",
		     count_op(RADIANT_ACT_OP_QUERY));

	/* the rider goes: no keep-alive, and STOP after T as before */
	rider(0, RADIANT_FAN_LEVEL_NONE);
	run_ms(70000);
	zassert_equal(distinct_op(RADIANT_ACT_OP_STOP), 1);
	zassert_equal(fx.fan.requested, 0);
}

/* A fan that holds on communication loss is sent no keep-alive: one query
 * at most, which asks the policy. */
ZTEST(fan_sink, test_no_keepalive_for_a_holding_fan)
{
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(3 * 60 * 1000);
	zassert_true(status().keepalives <= 1u, "%u", status().keepalives);
	zassert_true(count_op(RADIANT_ACT_OP_QUERY) <= 1);
	zassert_equal(fx.fan.requested, 66);
}

/* A1: a refused STOP is no refused target: REST (0 %) is still sent later. */
ZTEST(fan_sink, test_refused_stop_does_not_block_rest)
{
	const struct sent *stop;

	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(2000);
	rider(0, RADIANT_FAN_LEVEL_NONE);
	run_ms(59000);
	fx.up_to_fan = false;        /* the STOP goes out and is not heard */
	run_ms(1500);
	stop = last_of(RADIANT_ACT_OP_STOP);
	zassert_not_null(stop);
	answer(stop->h.counter, RADIANT_ACT_REJECTED,
	       RADIANT_ACT_R_NOT_PERMITTED);
	period();
	zassert_equal(status().last_opcode, RADIANT_ACT_OP_STOP);
	zassert_equal(status().last_state, RADIANT_ACT_REJECTED);
	fx.up_to_fan = true;
	run_ms(30000);
	zassert_equal(distinct_op(RADIANT_ACT_OP_STOP), 1,
		      "a refused STOP repeated");

	/* the rider is back, at rest: 0 % goes */
	rider(0, RADIANT_FAN_LEVEL_REST);
	run_ms(12000);
	expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), 0);
	zassert_equal(fx.fan.requested, 0);
}

/* A2: a STOP lost to a restart of the fan is owed again in the new session,
 * after Request Control. */
ZTEST(fan_sink, test_stop_lost_to_restart_is_sent_again)
{
	uint8_t sc;
	bool found = false;

	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(2000);
	rider(0, RADIANT_FAN_LEVEL_NONE);
	run_ms(59000);
	fx.up_to_fan = false;
	run_ms(2000);                /* the STOP goes and is not heard */
	zassert_true(count_op(RADIANT_ACT_OP_STOP) > 0);
	radiant_act_power_loss(&fx.core, fx.now, 0);
	(void)radiant_act_fan_local_speed(&fx.core, fx.now, 100); /* by hand */
	fx.up_to_fan = true;
	run_ms(30000);
	sc = (uint8_t)(fx.core.session_id & 0xFFu);
	for (int i = 0; i < fx.nlog; i++) {
		found = found || (fx.log[i].body[0] == RADIANT_ACT_OP_STOP &&
				  fx.log[i].h.session_check == sc &&
				  fx.log[i].reached);
	}
	zassert_true(found, "no STOP in the new session");
	zassert_equal(fx.fan.requested, 0);
}

/* A5: after a restart Request Control goes first in the new session; the
 * command in flight is not resent ahead of it. */
ZTEST(fan_sink, test_restart_control_before_target)
{
	uint32_t sid;
	uint8_t sc;
	int first = -1;

	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_EASY);
	run_ms(12000);
	fx.up_to_bridge = false;     /* the next answer is lost */
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(500);
	sid = fx.core.session_id;
	radiant_act_power_loss(&fx.core, fx.now, 0);
	zassert_not_equal(fx.core.session_id, sid);
	fx.up_to_bridge = true;
	run_ms(15000);
	sc = (uint8_t)(fx.core.session_id & 0xFFu);
	for (int i = 0; i < fx.nlog && first < 0; i++) {
		if (fx.log[i].h.session_check == sc) {
			first = i;
		}
	}
	zassert_true(first >= 0);
	zassert_equal(fx.log[first].body[0], RADIANT_ACT_OP_REQUEST_CONTROL,
		      "opcode 0x%02x first in the new session",
		      fx.log[first].body[0]);
	expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), 100);
	zassert_equal(fx.fan.requested, 100);
}

/* A6: a SET_SPEED answered *superseded* is asserted again. */
ZTEST(fan_sink, test_superseded_is_asserted_again)
{
	const struct sent *mv;
	int n;

	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_EASY);
	run_ms(12000);
	fx.up_to_fan = false;
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	run_ms(500);
	mv = last_of(RADIANT_ACT_OP_MOVE_TO);
	expect_speed_cmd(mv, 60);
	answer(mv->h.counter, RADIANT_ACT_SUPERSEDED, RADIANT_ACT_R_NONE);
	period();
	zassert_equal(status().last_state, RADIANT_ACT_SUPERSEDED);
	zassert_equal(status().sent, -1, "superseded taken as the speed");
	fx.up_to_fan = true;
	n = distinct();
	run_ms(12000);
	zassert_equal(distinct(), n + 1);
	expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), 60);
	zassert_equal(fx.fan.requested, 66);
}

/* A7: an override learned from a refusal ends only on a page 1 newer than
 * the refusal; an old page 1 (the same SEQ) does not start a refusal loop. */
ZTEST(fan_sink, test_override_from_refusal_needs_newer_page1)
{
	const struct sent *mv;
	struct radiant_act_fan_page1 p1;
	uint8_t seq;
	int n;

	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_EASY);
	run_ms(12000);
	radiant_act_fan_page1_now(&fx.core, &p1);
	seq = p1.seq;
	inject_page1(seq, false);
	fx.up_to_fan = false;
	fx.up_to_bridge = false;
	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	(void)radiant_bridge_drain();
	radiant_fan_sink_run(fx.now);
	mv = last_of(RADIANT_ACT_OP_MOVE_TO);
	expect_speed_cmd(mv, 60);
	answer(mv->h.counter, RADIANT_ACT_BLOCKED, RADIANT_ACT_R_OVERRIDDEN);
	radiant_fan_sink_run(fx.now);
	zassert_true(status().overridden);
	n = distinct();

	/* a page 1 as old as the refusal: still overridden, nothing sent */
	for (int i = 0; i < 12; i++) {
		fx.now += 1000;
		inject_page1(seq, false);
		radiant_fan_sink_run(fx.now);
	}
	zassert_true(status().overridden, "ended by an old page 1");
	zassert_equal(distinct(), n, "a refusal loop");

	/* a newer one (SEQ moved on) ends it: the target goes once */
	fx.now += 1000;
	inject_page1((uint8_t)(seq + 1u), false);
	radiant_fan_sink_run(fx.now);
	zassert_false(status().overridden);
	zassert_equal(distinct(), n + 1);
}

/* A8: the bus sink's reset gives the controller its own io back. */
ZTEST(fan_sink, test_reset_keeps_the_application_io)
{
	radiant_fan_sink_reset();
	zassert_equal(fx.ctl.io.user, (void *)&fx);
	zassert_equal(fx.ctl.io.persist, persist);
	radiant_fan_sink_attach_ctl(&fx.ctl, &SINK_IO);
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_EASY);
	run_ms(2000);
	zassert_true(fx.persists >= 1, "the persist hook was lost");
}

/* Bench 2026-12-21 (B5): the fan's tagged answer comes once, in its next
 * message, and a burst of ours in that window breaks both. Copies one fan
 * period apart always met the answer to the copy before: the fan ran
 * Request Control again and again (6 ran, 64 bursts broken), the bridge
 * never heard it answered, and no speed ever went. The air model of this
 * channel: rest (the bench's 70 bpm), then easy (130), then zone 3 (165). */
ZTEST(fan_sink, test_answer_window_left_clear)
{
	struct radiant_act_fan_page1 p1;

	start_fan(true);
	fx.air_model = true;
	run_ms(1000);

	rider(0, RADIANT_FAN_LEVEL_REST);
	run_ms(5000);
	zassert_true(status().controlling, "Request Control never answered");
	zassert_equal(status().sent, 0, "sent %d", status().sent);
	expect_speed_cmd(last_of(RADIANT_ACT_OP_MOVE_TO), 0);

	rider(0, RADIANT_FAN_LEVEL_EASY);
	run_ms(12000);
	zassert_equal(fx.fan.requested, 33, "requested %u", fx.fan.requested);
	zassert_equal(status().sent, 30);

	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(12000);
	zassert_equal(fx.fan.requested, 100, "requested %u", fx.fan.requested);

	/* and the keep-alive holds it past the fan's T (30 s) */
	run_ms(2 * 60 * 1000);
	radiant_act_fan_page1_now(&fx.core, &p1);
	zassert_false(p1.at_fallback);
	zassert_equal(fx.fan.requested, 100);
	zassert_equal(distinct_op(RADIANT_ACT_OP_REQUEST_CONTROL), 1, "%d Request Control",
		      distinct_op(RADIANT_ACT_OP_REQUEST_CONTROL));
	zassert_true(fx.broken <= 4, "%d lost to collisions", fx.broken);
}

/* Bench 2026-12-21, B5 (b5_s1c): zone 3 held the fan at 100 % on keep-alives
 * alone, 27 of the bridge's 60 bursts broke on the air, and each keep-alive
 * went once. Two lost in a row: the third goes T/3 x 3 after the last the
 * fan took - a hair past its T - so the fan stopped by rule just before it,
 * and it cleared *at fallback* before any page 1 showed the bit. The fan
 * ramped to 0 % and stayed there; the sink held "sent 100". A keep-alive
 * whose answer is not heard is copied, as a command is: the fan never
 * stops. */
ZTEST(fan_sink, test_lost_keepalives_do_not_stop_the_fan)
{
	start_fan(true);
	fx.hide_fallback = true;
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(30000);
	zassert_equal(fx.fan.requested, 100);
	zassert_true(status().keepalives >= 2, "%u", status().keepalives);

	fx.drop_queries = 2;
	for (int i = 0; i < 60000 / PERIOD_MS; i++) {
		period();
		zassert_equal(fx.fan.requested, 100, "the fan stopped at %lld ms",
			      (long long)fx.now);
	}
	zassert_equal(fx.drop_queries, 0, "the keep-alives were not sent");
	zassert_false(fx.core.at_fallback);
	zassert_equal(status().sent, 100);
	zassert_equal(status().comm_gaps, 0u);
}

/* The same with every copy of six keep-alives lost (every T/6: T passes):
 * the fan stops by rule and the next keep-alive it takes clears *at
 * fallback* unseen. Its answer comes T or more after the keep-alive before
 * it was first sent, so the sink sends the target again, once. */
ZTEST(fan_sink, test_unseen_fallback_target_again)
{
	int moves;
	uint8_t lowest = 100;

	start_fan(true);
	fx.hide_fallback = true;
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(30000);
	zassert_equal(fx.fan.requested, 100);
	moves = distinct_op(RADIANT_ACT_OP_MOVE_TO);

	fx.drop_queries = 18; /* six keep-alives, three copies each */
	for (int i = 0; i < 60000 / PERIOD_MS; i++) {
		period();
		lowest = MIN(lowest, fx.fan.requested);
	}
	zassert_equal(fx.drop_queries, 0, "the keep-alives were not sent");
	zassert_equal(lowest, 0, "never fell back");
	zassert_equal(fx.fan.requested, 100, "requested %u", fx.fan.requested);
	zassert_false(fx.core.at_fallback);
	zassert_equal(status().comm_gaps, 1u, "%u", status().comm_gaps);
	zassert_equal(distinct_op(RADIANT_ACT_OP_MOVE_TO), moves + 1, "%d moves",
		      distinct_op(RADIANT_ACT_OP_MOVE_TO) - moves);
	zassert_equal(status().sent, 100);
}

/* Owner ruling 83: the fan's own automation starts it at once after it
 * stopped by rule, so page 1 never shows *at fallback*. The sink notices all
 * the same, by the time between the keep-alives the fan took, and sends its
 * target again. */
ZTEST(fan_sink, test_fallback_then_own_automation_target_again)
{
	struct radiant_act_fan_page1 p1;
	int fell = 0;

	start_fan(true);
	fx.hide_fallback = true; /* the stop and the start between two pages */
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(30000);
	zassert_equal(fx.fan.requested, 100);

	fx.drop_queries = 18; /* six keep-alives, three copies each */
	for (int i = 0; i < 60000 / PERIOD_MS; i++) {
		period();
		if (fx.core.at_fallback) {
			fell++;
			fx.core.mode = RADIANT_ACT_MODE_AUTOMATIC;
			zassert_true(radiant_act_fan_automatic(&fx.core, fx.now,
							       33, 16));
			radiant_act_fan_page1_now(&fx.core, &p1);
			zassert_false(p1.at_fallback);
		}
	}
	zassert_equal(fell, 1, "%d fallbacks", fell);
	zassert_equal(status().comm_gaps, 1u, "%u", status().comm_gaps);
	zassert_equal(fx.fan.requested, 100, "requested %u", fx.fan.requested);
	zassert_equal(status().sent, 100);
}

/* Owner ruling 88: the rider starts the fan at the fan after it stopped by
 * rule. *At fallback* ends, the override shows, and the sink leaves the
 * rider's speed alone when its bursts get through again. */
ZTEST(fan_sink, test_fallback_then_own_knob_is_the_riders)
{
	struct radiant_act_fan_page1 p1;

	start_fan(true);
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(30000);
	zassert_equal(fx.fan.requested, 100);

	fx.up_to_fan = false;
	run_ms(40000);
	zassert_true(fx.core.at_fallback);
	(void)radiant_act_fan_local_speed(&fx.core, fx.now, 33);
	radiant_act_fan_page1_now(&fx.core, &p1);
	zassert_false(p1.at_fallback);
	zassert_true(p1.override);
	run_ms(2000);                /* page 1 is heard */
	fx.up_to_fan = true;
	run_ms(60000);
	zassert_equal(fx.fan.requested, 33, "requested %u", fx.fan.requested);
	zassert_true(status().overridden);
}

/* ── Bench 2026-12-21, B5 b5_s1d: a link that breaks 44 % of the bursts ──── */

/* The fan's lowest requested speed over `ms`. */
static uint8_t lowest_over(int64_t ms)
{
	uint8_t lowest = fx.fan.requested;

	for (int64_t i = 0; i < ms / PERIOD_MS; i++) {
		period();
		lowest = MIN(lowest, fx.fan.requested);
	}
	return lowest;
}

/* Each command's first burst and its copy at 1 s break: only the copy at
 * 2 s arrives. With the fan's default maximum age (1 s) it arrived
 * *expired* and ran nothing, and the sink backed off 10 s, then 20 s (the
 * fan at 0 % for 35 s after a fallback). The sink's commands carry a
 * maximum age past the last copy: the copy runs. */
ZTEST(fan_sink, test_late_copy_still_runs)
{
	start_fan(true);
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_EASY);
	run_ms(15000);
	zassert_equal(fx.fan.requested, 33);

	fx.late_only = true;
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(4000);
	zassert_equal(fx.fan.requested, 100, "requested %u", fx.fan.requested);
	zassert_equal(status().sent, 100, "sent %d", status().sent);
	zassert_not_equal(status().last_state, RADIANT_ACT_EXPIRED);
	zassert_equal(last_of(RADIANT_ACT_OP_MOVE_TO)->h.max_age_code,
		      RADIANT_FAN_SINK_MAX_AGE_CODE);
}

/* The zone 2 -> zone 3 change of b5_s1d: SET_SPEED 100 given up (no burst
 * reached the fan), control dropped and a 10 s hold; then Request Control
 * reached the fan only late, was answered *expired*, and that was taken as
 * a refusal: 30 s more, twice, with no keep-alive while not in control. The
 * fan stopped by rule in zone 3 and held 0 % for 34 s. Now *expired* is no
 * refusal, a late copy runs, and the keep-alive goes on: the fan is never
 * at 0 % and reaches the zone 3 speed. */
ZTEST(fan_sink, test_expired_request_control_is_not_a_refusal)
{
	uint8_t lowest;

	start_fan(true);
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_EASY);
	run_ms(15000);
	zassert_equal(fx.fan.requested, 33);

	fx.up_to_fan = false;
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(4000);
	zassert_false(status().controlling, "SET_SPEED not given up");
	fx.up_to_fan = true;
	fx.late_only = true;
	lowest = lowest_over(90000);
	zassert_true(lowest > 0, "the fan stopped by rule in zone 3");
	zassert_false(fx.core.at_fallback);
	zassert_equal(fx.fan.requested, 100, "requested %u", fx.fan.requested);
	zassert_true(status().controlling);
}

/* After a given-up command the next waits, doubling while nothing answers
 * (10, 20, 40 s ...): the hold holds back commands, not the keep-alive.
 * The fan hears the bridge and its answers are lost: with only Request
 * Control between the holds, 40 s passed with nothing sent and the fan
 * stopped by rule. */
ZTEST(fan_sink, test_keepalive_through_backoff)
{
	uint8_t lowest;

	start_fan(true);
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_EASY);
	run_ms(15000);
	zassert_equal(fx.fan.requested, 33);

	fx.drop_tagged = true;
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	lowest = lowest_over(150000);
	zassert_true(lowest > 0, "stopped by rule in the hold");
	zassert_false(fx.core.at_fallback);
	zassert_true(status().fan_heard);
	zassert_false(status().controlling, "an answer was heard");

	fx.drop_tagged = false;
	run_ms(320000);
	zassert_equal(fx.fan.requested, 100, "requested %u", fx.fan.requested);
	zassert_equal(status().sent, 100, "sent %d", status().sent);
}

/* Six keep-alive bursts lost in a row (two keep-alives and their copies)
 * no longer let T pass: with keep-alives every T/3 they did, and in the
 * 20 minutes of b5_s1d it happened (the fan at 0 % from 100 % at 668 s). */
ZTEST(fan_sink, test_six_lost_keepalive_bursts_hold_the_fan)
{
	uint8_t lowest;

	start_fan(true);
	fx.hide_fallback = true;
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(30000);
	zassert_equal(fx.fan.requested, 100);

	fx.drop_queries = 6;
	lowest = lowest_over(60000);
	zassert_equal(fx.drop_queries, 0, "the keep-alives were not sent");
	zassert_equal(lowest, 100, "the fan stopped by rule");
	zassert_false(fx.core.at_fallback);
	zassert_equal(status().comm_gaps, 0u);
}

/* A SET_SPEED answered *expired* (heard, too late to run) ran nothing: it
 * goes again at once, not after a 10 s back-off and the minimum interval.
 * A second in a row waits the minimum interval: a fan that keeps commands
 * waiting is not sent one a second. */
ZTEST(fan_sink, test_expired_speed_goes_again_at_once)
{
	const struct sent *mv;
	int n;

	start_fan(true);
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_EASY);
	run_ms(15000);
	zassert_equal(fx.fan.requested, 33);

	fx.up_to_fan = false;
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(1500);
	mv = last_of(RADIANT_ACT_OP_MOVE_TO);
	expect_speed_cmd(mv, 100);
	answer(mv->h.counter, RADIANT_ACT_EXPIRED, RADIANT_ACT_R_NONE);
	period();
	zassert_equal(status().last_state, RADIANT_ACT_EXPIRED);
	n = distinct_op(RADIANT_ACT_OP_MOVE_TO);
	run_ms(1500);
	zassert_equal(distinct_op(RADIANT_ACT_OP_MOVE_TO), n + 1,
		      "not sent again at once");
	mv = last_of(RADIANT_ACT_OP_MOVE_TO);
	answer(mv->h.counter, RADIANT_ACT_EXPIRED, RADIANT_ACT_R_NONE);
	period();
	run_ms(5000);
	zassert_equal(distinct_op(RADIANT_ACT_OP_MOVE_TO), n + 1,
		      "a second expired sent again at once");

	fx.up_to_fan = true;
	run_ms(10000);
	zassert_equal(fx.fan.requested, 100, "requested %u", fx.fan.requested);
}

/* Request Control answered *expired* is no refusal: it goes again at once,
 * not 30 s later (b5_s1d: twice, and the fan stopped by rule). */
ZTEST(fan_sink, test_expired_request_control_goes_again)
{
	const struct sent *rc;

	start_fan(true);
	run_ms(1000);
	rider(0, RADIANT_FAN_LEVEL_EASY);
	run_ms(15000);
	zassert_equal(fx.fan.requested, 33);

	fx.up_to_fan = false;
	rider(0, RADIANT_FAN_LEVEL_ZONE3);
	run_ms(4000);
	zassert_false(status().controlling, "SET_SPEED not given up");
	run_ms(10000);               /* the hold, then Request Control */
	rc = last_of(RADIANT_ACT_OP_REQUEST_CONTROL);
	zassert_not_null(rc);
	zassert_equal(distinct_op(RADIANT_ACT_OP_REQUEST_CONTROL), 2);
	answer(rc->h.counter, RADIANT_ACT_EXPIRED, RADIANT_ACT_R_NONE);
	period();
	zassert_equal(status().last_opcode, RADIANT_ACT_OP_REQUEST_CONTROL);
	zassert_equal(status().last_state, RADIANT_ACT_EXPIRED);

	fx.up_to_fan = true;
	run_ms(5000);
	zassert_true(status().controlling, "Request Control held back");
	zassert_equal(fx.fan.requested, 100, "requested %u", fx.fan.requested);
}

/* Any page from anybody on the fan's channel, between the fan's own: no page
 * makes a burst out of turn, and once they stop the fan follows the rider. */
ZTEST(fan_sink, test_arbitrary_pages)
{
	static const uint8_t pages[] = {
		RADIANT_ACT_PAGE_STATE, RADIANT_ACT_PAGE_STATUS, RADIANT_ACT_PAGE_DISCOVERY,
		RADIANT_ACT_PAGE_DISCOVERY_2,
	};
	static uint8_t data[16];
	uint32_t seed = 0xFA2u;
	uint32_t last = 0u;
	uint32_t session;
	unsigned int seen;

	rider(0, RADIANT_FAN_LEVEL_ZONE2);
	for (unsigned int i = 0u; i < 6000u; i++) {
		size_t len = (sweep_rnd(&seed) & 1u) != 0u ? 16u : 8u;
		uint8_t *d = &data[sizeof(data) - len];

		sweep_at(i);
		sweep_bytes(&seed, data, sizeof(data));
		sweep_body(&seed, pages, ARRAY_SIZE(pages), d);
		if (d[0] == RADIANT_ACT_PAGE_STATUS && (i & 3u) != 0u) {
			radiant_act_put_le(&d[2], last, 2u); /* of its last command */
			d[1] = (uint8_t)((d[1] & 0x0Fu) | (fx.ctl.slot << 4));
		}
		session = fx.ctl.session_id;
		zassert_equal(radiant_fan_sink_heard(fx.now, d, len, NULL), 0);
		seen = 0u;
		for (size_t k = 0u; k < ARRAY_SIZE(fx.ctl.procs); k++) {
			seen += fx.ctl.procs[k].used && fx.ctl.procs[k].seen &&
				fx.ctl.procs[k].seen_ms == fx.now;
		}
		(void)sweep_took("page 33 of its command", 0u, seen != 0u);
		(void)sweep_took("page 48, a new session", 0u, fx.ctl.session_id != session);
		fx.nlog = 0;
		period();
		zassert_true(fx.nlog <= 1, "%d bursts in a period", fx.nlog);
		last = fx.nlog != 0 ? fx.log[0].h.counter : last;
		(void)sweep_took("command sent", 0u, fx.nlog != 0);
	}
	sweep_reached(20u);
	fx.nlog = 0;
	run_ms(60 * 1000);
	zassert_equal(fx.fan.requested, 66, "%u", fx.fan.requested);
}
