/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The dongle's controller of an Equipment Component (src/act_link.c) end to
 * end on native_sim against the real component core with a real kind
 * (apps/equipment's eq_glue.c with radiant_act_fan.c and
 * radiant_act_strength.c) over a simulated channel: the configuration
 * window and the join with Set Controller Role, a command completed with
 * its basis, the adapter's view of the result, a new session at the
 * component (the outstanding command fails *restart* and is not sent
 * again; control is asked for again), a silent component (no answer), and
 * the coordinator over two kinds with a configured member that is missing.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_fan.h>
#include <radiant/radiant_act_strength.h>
#include <radiant/radiant_fan_sink.h>

#include "act_coord.h"
#include "act_kind.h"
#include "act_link.h"
#include "act_text.h"
#include "eq_glue.h"

#define TICK_MS 125

/* ── The components ─────────────────────────────────────────────────────── */

static struct radiant_act_fan fan_state;
static struct radiant_strength strength_state;

static void fan_configure(struct radiant_act_config *cfg)
{
	struct radiant_act_fan_config fc;

	radiant_act_fan_config_defaults(&fc);
	fc.spin_up_ms = 1000;
	fc.spin_down_ms = 1000;
	radiant_act_fan_configure(&fc, cfg);
	cfg->has_battery = false;
	radiant_act_fan_init(&fan_state, &fc);
}

static void strength_configure(struct radiant_act_config *cfg)
{
	struct radiant_strength_config sc;

	memset(&sc, 0, sizeof(sc));
	sc.stored_sets = 2;
	sc.stored_attempts = 4;
	radiant_act_strength_configure(cfg, &strength_state, &sc, 0u);
}

static const struct eq_kind fan_kind = {
	.name = "fan", .kind = RADIANT_ACT_KIND_FAN, .ops = &radiant_act_fan_ops,
	.state = &fan_state, .configure = fan_configure,
};

static const struct eq_kind strength_kind = {
	.name = "strength", .kind = RADIANT_ACT_KIND_STRENGTH,
	.ops = &radiant_act_strength_ops, .state = &strength_state,
	.configure = strength_configure,
};

/* One component, the dongle's link to it, and the air between them. */
struct comp {
	const struct eq_kind *k;
	const struct act_kind *ak;
	struct eq_glue g;
	struct act_link l;
	struct act_view view;
	uint16_t devnum;
	int period_ms;
	int64_t next;
	bool on;           /* transmitting */
	bool frame;
	uint8_t f[8];
	bool burst;
	uint8_t b[24];
	bool x_auth;            /* page 1 carries X_AUTH */
	bool radio_busy;        /* the radio refuses every burst */
	int lose_frame0;        /* page 60 frame 0s the dongle does not hear */
	int frame0_lost;
	/* tagged page 33s of a terminal state the dongle does not hear (lost
	 * on the air; the component never sends one again) */
	int lose_tagged_end;
	int tagged_end_lost;
	/* tagged page 33s of any state the dongle does not hear */
	int lose_tagged;
	int tagged_lost;
	bool late_event;        /* a burst reaches the component; its transfer
				 * event is left to the test (late_sent) */
	int late_sent;          /* bursts delivered with no event yet */
	int bursts;             /* bursts the radio took */
	/* the last burst the radio took: its head and when */
	struct radiant_act_cmd_head taken;
	int64_t taken_t;
	struct act_pairing stored;
	struct act_pairing stored_old;  /* the old slot still to be removed */
	int persists;
	bool persist_fails;     /* the store refuses */
	/* the last result the link reported */
	int results;
	uint32_t tag;
	uint8_t state;
	uint8_t reason;
	bool final_seen;
	int64_t final_t;        /* when the final result came */
	uint8_t final_q;        /* the link's queue then */
	/* a command asked for from inside the result callback, once */
	bool again;
	uint8_t again_body[8];
	uint8_t again_len;
	int again_rc;
};

static struct comp comps[2];
static int64_t now;
static uint32_t rng = 0x2468ACE1u;
static struct act_coord coord;

static uint32_t rnd(void *user, uint8_t bits)
{
	(void)user;
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return bits >= 32 ? rng : (rng & ((1u << bits) - 1u));
}

static int send_frame(void *user, const uint8_t frame[8])
{
	struct comp *c = user;

	if (c->frame || c->burst) {
		return -EBUSY;
	}
	memcpy(c->f, frame, 8);
	c->frame = true;
	return 0;
}

static int send_burst(void *user, const uint8_t burst[24])
{
	struct comp *c = user;

	if (c->frame || c->burst || c->radio_busy) {
		return -EBUSY;
	}
	memcpy(c->b, burst, 24);
	c->burst = true;
	c->bursts++;
	(void)radiant_act_cmd_decode(burst, 24, &c->taken);
	c->taken_t = now;
	return 0;
}

static int persist(void *user, const struct act_pairing *p)
{
	struct comp *c = user;

	if (c->persist_fails) {
		return -EIO;
	}
	c->stored = *p;
	c->persists++;
	return 0;
}

static int keep_old(void *user, const struct act_pairing *p)
{
	struct comp *c = user;

	if (c->persist_fails) {
		return -EIO;
	}
	c->stored_old = *p;
	return 0;
}

static void result(void *user, uint32_t tag, uint8_t state, uint8_t reason)
{
	struct comp *c = user;

	if (act_coord_is_tag(tag)) {
		(void)act_coord_member_result(&coord, tag, state, reason);
		return;
	}
	c->results++;
	c->tag = tag;
	c->state = state;
	c->reason = reason;
	if (c->again) {
		c->again = false;
		c->again_rc = act_link_command(&c->l, now, c->again_body, c->again_len, tag + 1u);
	}
	if (state == RADIANT_ACT_STATE_NONE || radiant_act_state_terminal(state)) {
		c->final_seen = true;
		c->final_t = now;
		c->final_q = c->l.q_n;
	}
}

static void comp_start(struct comp *c)
{
	static const struct radiant_act_io io = { .random = rnd };
	struct radiant_act_config cfg;

	eq_glue_config(c->k, &cfg);
	cfg.devnum = c->devnum;
	cfg.x_auth = c->x_auth;
	zassert_ok(eq_glue_init(&c->g, c->k, &cfg, &io, now));
	c->on = true;
}

static void link_restart(struct comp *c, const struct act_pairing *restored,
			 const struct act_pairing *old)
{
	const struct act_link_io io = {
		.user = c, .send_frame = send_frame, .send_burst = send_burst,
		.persist = persist, .persist_old = keep_old, .result = result,
	};

	act_link_init(&c->l, &io, restored, old);
	act_view_init(&c->view, c->ak);
}

static void link_start(struct comp *c, const struct act_pairing *restored)
{
	link_restart(c, restored, NULL);
}

/* One channel period of `c`: its message, the dongle hears it, and what the
 * dongle queued goes in the reply slot. */
static void slot(struct comp *c)
{
	struct radiant_act_tx tx;
	uint8_t buf[16];

	if (!c->on || !eq_glue_slot(&c->g, now, &tx)) {
		return;
	}
	memcpy(buf, tx.packets[0], 8);
	if (tx.npackets == 1u && buf[0] == RADIANT_ACT_PAGE_PAIRING && buf[1] == 0x06u &&
	    c->lose_frame0 > 0) {
		c->lose_frame0--;
		c->frame0_lost++;
		return;         /* not heard: no reply slot either */
	}
	if (tx.npackets == 2u && buf[0] == RADIANT_ACT_PAGE_STATUS &&
	    radiant_act_state_terminal(buf[1] & 0x0Fu) && c->lose_tagged_end > 0) {
		c->lose_tagged_end--;
		c->tagged_end_lost++;
		return;         /* not heard: no reply slot either */
	}
	if (tx.npackets == 2u && buf[0] == RADIANT_ACT_PAGE_STATUS && c->lose_tagged > 0) {
		c->lose_tagged--;
		c->tagged_lost++;
		return;
	}
	if (tx.npackets == 2u) {
		memcpy(&buf[8], tx.packets[1], 8);
	} else {
		act_view_hear(&c->view, now, buf);
	}
	act_link_hear(&c->l, now, c->devnum, buf, 8u * tx.npackets);
	if (c->frame) {
		c->frame = false;
		(void)eq_glue_frame(&c->g, now, c->f);
		act_link_sent(&c->l, now, true);
	} else if (c->burst) {
		c->burst = false;
		(void)eq_glue_burst(&c->g, now, 0, false, &c->b[0]);
		(void)eq_glue_burst(&c->g, now, 1, false, &c->b[8]);
		(void)eq_glue_burst(&c->g, now, 2, true, &c->b[16]);
		if (c->late_event) {
			c->late_sent++;
		} else {
			act_link_sent(&c->l, now, true);
		}
	}
}

static void ticks(int n)
{
	for (int i = 0; i < n; i++) {
		for (int k = 0; k < 2; k++) {
			struct comp *c = &comps[k];

			if (c->k == NULL) {
				continue;
			}
			if (now >= c->next) {
				slot(c);
				c->next += c->period_ms;
			}
		}
		now += TICK_MS;
		for (int k = 0; k < 2; k++) {
			if (comps[k].k != NULL) {
				radiant_act_advance(&comps[k].g.core, now);
				act_link_tick(&comps[k].l, now);
			}
		}
	}
}

static void pair(struct comp *c, uint8_t role)
{
	uint8_t scalar[32];

	for (int i = 0; i < 32; i++) {
		scalar[i] = (uint8_t)rnd(NULL, 8);
	}
	zassert_ok(radiant_act_open_window(&c->g.core, now, RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	link_start(c, NULL);
	zassert_ok(act_link_pair(&c->l, now, c->k->kind, scalar, c->g.core.device_type,
				 (uint16_t)(c->period_ms * 32768 / 1000), role));
	zassert_true(act_link_candidate(&c->l, now, c->devnum));
	for (int i = 0; i < 2400 && !(c->l.state == ACT_READY && c->l.step == ACT_STEP_DONE) &&
			c->l.state != ACT_FAILED; i++) {
		ticks(1);
	}
	zassert_equal(c->l.state, ACT_READY, "state %d", c->l.state);
	zassert_equal(c->l.step, ACT_STEP_DONE);
}

/* Until joined, or failed, or `max_ticks`. */
static void run_pairing(struct comp *c, int max_ticks)
{
	for (int i = 0; i < max_ticks && !(c->l.state == ACT_READY && c->l.step == ACT_STEP_DONE) &&
			c->l.state != ACT_FAILED; i++) {
		ticks(1);
	}
}

/* The dongle's way (act_ctrl.c): the pairing opened on a channel already
 * tracking the component, no candidate named by hand. */
static void pair_open(struct comp *c, uint8_t role)
{
	uint8_t scalar[32];

	for (int i = 0; i < 32; i++) {
		scalar[i] = (uint8_t)rnd(NULL, 8);
	}
	link_start(c, NULL);
	zassert_ok(act_link_pair(&c->l, now, c->k->kind, scalar, c->g.core.device_type,
				 (uint16_t)(c->period_ms * 32768 / 1000), role));
}

static int command(struct comp *c, const char *text, uint32_t tag)
{
	struct act_text_req r;

	zassert_ok(act_text_component(text, strlen(text), c->ak, 1, &r), "%s", text);
	zassert_equal(r.op, ACT_TEXT_COMMAND);
	c->final_seen = false;
	return act_link_command(&c->l, now, r.body, r.len, tag);
}

static void works(struct comp *c, const char *text, uint32_t tag);

static void wait_final(struct comp *c, int max_ticks)
{
	for (int i = 0; i < max_ticks && !c->final_seen; i++) {
		ticks(1);
	}
	zassert_true(c->final_seen, "no final result");
}

static void before(void *f)
{
	(void)f;
	memset(comps, 0, sizeof(comps));
	now = 1000;
	comps[0].k = &fan_kind;
	comps[0].ak = &act_kind_fan;
	comps[0].devnum = 0x6201u;
	comps[0].period_ms = 250;
	comps[0].next = now;
	comp_start(&comps[0]);
	link_start(&comps[0], NULL);
}

ZTEST_SUITE(act_link, NULL, NULL, before, NULL, NULL);

/* The window, Request Control, and the role asked for in the slot. */
ZTEST(act_link, test_pair_join_and_role)
{
	struct comp *c = &comps[0];
	const struct radiant_act_slot *s;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	zassert_true(c->stored.valid, "the pairing is stored");
	zassert_equal(c->stored.devnum, c->devnum);
	zassert_true(c->stored.role_set, "Set Controller Role answered");
	s = &c->g.core.slots[c->l.p.slot];
	zassert_true(s->used && s->has_key);
	zassert_false(s->pending, "Request Control confirmed the slot");
	zassert_equal(s->role, RADIANT_ACT_ROLE_HEAD_UNIT, "role %u", s->role);
	zassert_equal(c->l.p.role, RADIANT_ACT_ROLE_HEAD_UNIT);
}

/* "move_to 40" runs, completes with its basis, and page 1 shows it. */
ZTEST(act_link, test_command_completes)
{
	struct comp *c = &comps[0];
	char json[512];

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	zassert_ok(command(c, "move_to 40", 11));
	wait_final(c, 200);
	zassert_equal(c->tag, 11);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED, "state %u reason %u", c->state,
		      c->reason);
	zassert_true(c->results >= 2, "a progress state before the end (%d)", c->results);
	ticks(40);            /* page 1 comes round between the status pages */
	zassert_true(act_view_json(&c->view, now, c->devnum, "ready", c->l.p.role, json,
				   sizeof(json)) > 0);
	zassert_not_null(strstr(json, "\"speed\":40"), "%s", json);
	zassert_false(act_link_busy(&c->l));
	/* the broadcast page 33s after a tagged *completed* ask for nothing */
	zassert_equal(c->l.n.asks, 0u, "asks %u", c->l.n.asks);
}

/* The component sends a change's tagged page 33 once (14.2). Its *completed*
 * lost on the air left the command at *executing* until ACT_LINK_RUN_MS and
 * then "unknown" (bench 2026-12-20: 3 of 12). The broadcast page 33 after it
 * marks the command; it is asked for again under its own counter, answered
 * from the result, and not run again. */
ZTEST(act_link, test_lost_completed_answer_asked_again)
{
	struct comp *c = &comps[0];
	uint32_t ran;
	uint32_t bursts;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	ran = c->g.n.rx_bursts;
	c->lose_tagged_end = 1;
	zassert_ok(command(c, "move_to 40", 21));
	wait_final(c, 200);
	zassert_equal(c->tagged_end_lost, 1, "the completed answer was lost");
	zassert_equal(c->tag, 21);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED, "state %u reason %u", c->state,
		      c->reason);
	zassert_equal(c->l.n.asks, 1u, "asks %u", c->l.n.asks);
	zassert_equal(c->l.n.no_answer, 0u);
	/* the command and one ask reached the component, one procedure */
	bursts = c->g.n.rx_bursts - ran;
	zassert_equal(bursts, 2u, "bursts %u", bursts);
	ticks(20);
	zassert_false(act_link_busy(&c->l));
	zassert_equal(c->l.n.asks, 1u, "no ask after the result (%u)", c->l.n.asks);
}

/* A slow change (move_to 0 from 40 runs past 2.52 s, the age a retransmission
 * can carry): the ask still goes, with its age saturated, and its answer
 * lost twice is asked for again after the gap. */
ZTEST(act_link, test_lost_answer_of_a_slow_change_asked_again)
{
	struct comp *c = &comps[0];
	int64_t t_cmd;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	zassert_ok(command(c, "move_to 40", 31));
	wait_final(c, 200);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED);
	ticks(8);
	c->lose_tagged_end = 2;   /* the completed answer, and the first ask's */
	t_cmd = now;
	zassert_ok(command(c, "move_to 0", 32));
	wait_final(c, 400);
	zassert_equal(c->tagged_end_lost, 2);
	zassert_equal(c->tag, 32);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED, "state %u reason %u", c->state,
		      c->reason);
	zassert_equal(c->l.n.asks, 2u, "asks %u", c->l.n.asks);
	/* the last ask went past 2.52 s, where a retransmission stops, with
	 * its age saturated */
	zassert_true(c->taken_t - t_cmd > 2520, "ask at %lld ms", (long long)(c->taken_t - t_cmd));
	zassert_equal(c->taken.age, RADIANT_ACT_MAX_AGE_SO_FAR, "the ask's age %u",
		      c->taken.age);
}

/* Every answer lost, and a broadcast page 33 naming the command in every
 * period (a forger's, or a component's rotation): at most
 * RADIANT_ACT_CTL_ASKS asks, at least RADIANT_ACT_CTL_ASK_GAP_MS apart; the
 * command then ends as before (unknown at ACT_LINK_RUN_MS). */
ZTEST(act_link, test_asks_are_bounded)
{
	struct comp *c = &comps[0];
	struct radiant_act_p33 f = {
		.state = RADIANT_ACT_COMPLETED, .progress = 100, .remaining = 0,
		.reason_class = 15,
	};
	uint8_t page[8];
	int64_t first_ask = 0;
	int64_t last_ask = 0;
	uint32_t asks = 0u;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	c->lose_tagged_end = 1000;
	zassert_ok(command(c, "move_to 40", 41));
	ticks(1);
	zassert_true(c->l.cmds[0].sent);
	f.slot = c->l.p.slot;
	f.procedure = (uint16_t)(c->l.cmds[0].counter & 0xFFFFu);
	radiant_act_p33_encode(&f, page);
	for (int i = 0; i < 200; i++) {
		act_link_hear(&c->l, now, c->devnum, page, 8u);
		ticks(1);
		if (c->l.n.asks != asks) {
			asks = c->l.n.asks;
			if (first_ask == 0) {
				first_ask = now;
			} else {
				zassert_true(now - last_ask >= RADIANT_ACT_CTL_ASK_GAP_MS,
					     "asks %lld ms apart", (long long)(now - last_ask));
			}
			last_ask = now;
		}
	}
	zassert_false(c->final_seen);
	zassert_equal(c->l.n.asks, RADIANT_ACT_CTL_ASKS, "asks %u", c->l.n.asks);
}

/* Bench 2026-12-21 (ids 416, 508, 510): both tagged answers of a move_to 0
 * lost on the air. The ramp down outlasts ACT_LINK_ANSWER_MS, so the command
 * ended "unknown" mid-move while the broadcast page 33 showed it executing,
 * before the end that would have asked for its answer. The broadcast naming
 * its counter in progress keeps it waiting; the one showing it ended asks,
 * and the answer is the component's result. */
ZTEST(act_link, test_lost_answers_of_a_long_move_not_unknown)
{
	struct comp *c = &comps[0];
	int64_t t_cmd;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	zassert_ok(command(c, "move_to 40", 51));
	wait_final(c, 200);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED);
	ticks(8);
	/* 40 % down at 10 s per 100 %: 4 s, past ACT_LINK_ANSWER_MS */
	fan_state.cfg.spin_down_ms = 10000;
	c->lose_tagged = 2;       /* executing, and completed */
	t_cmd = now;
	zassert_ok(command(c, "move_to 0", 52));
	wait_final(c, 600);
	zassert_equal(c->tagged_lost, 2, "both answers lost (%d)", c->tagged_lost);
	zassert_equal(c->tag, 52);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED, "state %u reason %u at %lld ms",
		      c->state, c->reason, (long long)(c->final_t - t_cmd));
	zassert_true(c->final_t - t_cmd > ACT_LINK_ANSWER_MS, "ended at %lld ms",
		     (long long)(c->final_t - t_cmd));
	zassert_true(c->l.n.asks >= 1u, "asks %u", c->l.n.asks);
	zassert_equal(c->l.n.no_answer, 0u);
}

/* The broadcast page 33 of the command before (its counter's end) says
 * nothing of the next one: not asked for, not kept waiting, and it ends
 * "unknown" at ACT_LINK_ANSWER_MS as before when nothing of its own is
 * heard. Then a page naming its own counter in progress keeps the next
 * one waiting. */
ZTEST(act_link, test_previous_counters_end_is_not_this_ones)
{
	struct comp *c = &comps[0];
	struct radiant_act_p33 f = {
		.state = RADIANT_ACT_COMPLETED, .progress = 100, .remaining = 0,
		.reason_class = 15,
	};
	uint8_t page[8];
	uint32_t prev;
	uint32_t ran;
	int64_t t_cmd;
	int64_t seen;
	bool running;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	zassert_ok(command(c, "move_to 40", 61));
	wait_final(c, 200);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED);
	prev = c->taken.counter;
	ticks(8);
	f.slot = c->l.p.slot;
	f.procedure = (uint16_t)(prev & 0xFFFFu);
	radiant_act_p33_encode(&f, page);

	ran = c->g.n.rx_bursts;
	t_cmd = now;
	zassert_ok(command(c, "move_to 0", 62));
	for (int i = 0; i < 20 && c->g.n.rx_bursts == ran; i++) {
		ticks(1);
	}
	zassert_equal(c->g.n.rx_bursts, ran + 1u, "the component took it");
	c->on = false;            /* nothing of it heard from here */
	while (!c->final_seen && now - t_cmd < 2 * ACT_LINK_ANSWER_MS) {
		act_link_hear(&c->l, now, c->devnum, page, 8u);
		ticks(1);
	}
	zassert_true(c->final_seen);
	zassert_equal(c->tag, 62);
	zassert_equal(c->state, RADIANT_ACT_STATE_NONE);
	zassert_equal(c->reason, ACT_LINK_UNANSWERED);
	zassert_true(c->final_t - t_cmd >= ACT_LINK_ANSWER_MS &&
		     c->final_t - t_cmd < ACT_LINK_ANSWER_MS + 1000,
		     "ended at %lld ms", (long long)(c->final_t - t_cmd));
	zassert_equal(c->l.n.asks, 0u, "asked on another counter's end (%u)", c->l.n.asks);

	/* the next command, named by its own page in progress: it waits */
	c->on = true;
	ticks(8);
	ran = c->g.n.rx_bursts;
	t_cmd = now;
	zassert_ok(command(c, "move_to 40", 63));
	for (int i = 0; i < 20 && c->g.n.rx_bursts == ran; i++) {
		ticks(1);
	}
	zassert_equal(c->g.n.rx_bursts, ran + 1u);
	c->on = false;
	f.state = RADIANT_ACT_EXECUTING;
	f.progress = 0;
	f.procedure = (uint16_t)(c->taken.counter & 0xFFFFu);
	radiant_act_p33_encode(&f, page);
	act_link_hear(&c->l, now, c->devnum, page, 8u);
	zassert_true(radiant_act_ctl_seen(&c->l.ctl, c->taken.counter, &seen, &running));
	zassert_true(running);
	while (now - t_cmd < 3 * ACT_LINK_ANSWER_MS) {
		ticks(1);
	}
	zassert_false(c->final_seen, "ended while shown running");
}

/* A command refused by the component reports its reason. */
ZTEST(act_link, test_command_refused)
{
	struct comp *c = &comps[0];

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	/* an opcode the fan has not (no step name reaches it: as a body) */
	c->final_seen = false;
	zassert_ok(act_link_command(&c->l, now, (const uint8_t[]){ 0x1F }, 1u, 12));
	wait_final(c, 100);
	zassert_equal(c->state, RADIANT_ACT_REJECTED);
	zassert_equal(c->reason, RADIANT_ACT_R_NOT_SUPPORTED);
}

/* The component power-cycles while a command waits to go: the new
 * session's page 48 fails it *restart*, once; it is not sent again; the
 * link asks for control again and the next command runs. */
ZTEST(act_link, test_new_session_fails_restart)
{
	struct comp *c = &comps[0];
	struct eq_nvm_slot rec;
	uint8_t s;
	uint32_t old_session;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	old_session = c->l.ctl.session_id;
	s = c->l.p.slot;
	eq_nvm_slot_pack(&c->g.core.slots[s], &rec);
	c->on = false;                     /* off the air */
	zassert_ok(command(c, "move_to 70", 21));
	ticks(2);
	zassert_false(c->final_seen);
	comp_start(c);                     /* back, with a new session id */
	zassert_ok(eq_nvm_slot_apply(&c->g.core, s, &rec));
	c->next = now;
	wait_final(c, 40);
	zassert_equal(c->tag, 21);
	zassert_equal(c->state, RADIANT_ACT_FAILED);
	zassert_equal(c->reason, RADIANT_ACT_R_RESTART);
	zassert_equal(c->l.n.restarts, 1u);
	zassert_not_equal(c->l.ctl.session_id, old_session);
	ticks(40);
	zassert_equal(fan_state.requested, 0, "the failed command never ran");
	zassert_equal(c->l.step, ACT_STEP_DONE, "control asked for again");
	zassert_ok(command(c, "move_to 30", 22));
	wait_final(c, 200);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED, "state %u reason %u", c->state,
		      c->reason);
	zassert_equal(c->l.n.restarts, 1u, "reported once");
}

/* The component restarted and the dongle has not heard its new page 48
 * yet: a command sent under the old session is refused *stale session*
 * (never run), and goes again after Request Control under the new one,
 * under the same tag, and completes. */
ZTEST(act_link, test_stale_session_resent_after_control)
{
	struct comp *c = &comps[0];
	struct eq_nvm_slot rec;
	uint8_t s;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	s = c->l.p.slot;
	eq_nvm_slot_pack(&c->g.core.slots[s], &rec);
	comp_start(c);                     /* a new session id, not yet heard */
	zassert_ok(eq_nvm_slot_apply(&c->g.core, s, &rec));
	c->next = now;
	zassert_ok(command(c, "move_to 35", 51));
	wait_final(c, 200);
	zassert_equal(c->tag, 51);
	TC_PRINT("stale path: resends %u, state %u/%u\n", c->l.n.resends, c->state, c->reason);
	if (c->state == RADIANT_ACT_FAILED && c->reason == RADIANT_ACT_R_RESTART) {
		/* page 48 came first: the restart rule, as its own test */
		return;
	}
	zassert_equal(c->state, RADIANT_ACT_COMPLETED, "state %u reason %u", c->state,
		      c->reason);
	zassert_equal(fan_state.requested, 35);
	zassert_equal(c->l.step, ACT_STEP_DONE);
}

/* The bridge's fan sink shares the fan slot's controller: it hears the
 * pages in the link's place (act_link_io.hear_ctl), its bursts go out on
 * the link, and the dongle's own commands still complete beside it. */
static struct radiant_fan_sink fsink;

static int sink_hear(void *user, int64_t t, const uint8_t *data, size_t len, uint32_t *ctr)
{
	(void)user;
	return radiant_fan_sink_hear(&fsink, t, data, len, ctr);
}

static void sink_send(void *user, const uint8_t burst[24])
{
	struct comp *c = user;

	(void)act_link_send_raw(&c->l, burst);
}

ZTEST(act_link, test_fan_sink_shares_the_link)
{
	struct comp *c = &comps[0];
	struct radiant_fan_sink_cfg cfg;
	const struct radiant_fan_sink_io fio = { .user = c, .send = sink_send };
	int i;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	radiant_fan_sink_cfg_defaults(&cfg);
	radiant_fan_sink_init(&fsink, &cfg);
	radiant_fan_sink_attach(&fsink, &c->l.ctl, &fio);
	act_link_ctl_shared(&c->l, true);
	c->l.io.hear_ctl = sink_hear;
	for (i = 0; i < 400 && fan_state.requested != cfg.speed[RADIANT_FAN_LEVEL_ZONE2]; i++) {
		radiant_fan_sink_tick(&fsink, now, RADIANT_FAN_LEVEL_ZONE2);
		ticks(1);
	}
	zassert_equal(fan_state.requested, cfg.speed[RADIANT_FAN_LEVEL_ZONE2], "%u after %d",
		      fan_state.requested, i);
	zassert_ok(command(c, "set_oscillation 1", 61));
	for (i = 0; i < 200 && !c->final_seen; i++) {
		radiant_fan_sink_tick(&fsink, now, RADIANT_FAN_LEVEL_ZONE2);
		ticks(1);
	}
	zassert_true(c->final_seen);
	zassert_equal(c->tag, 61);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED, "state %u reason %u", c->state,
		      c->reason);
	radiant_fan_sink_detach(&fsink);
	act_link_ctl_shared(&c->l, false);
	c->l.io.hear_ctl = NULL;
}

/* A component that goes silent: the command went out and ends with no
 * answer, *unknown* (ACT_LINK_UNANSWERED): it may have run. */
ZTEST(act_link, test_silent_component_no_answer)
{
	struct comp *c = &comps[0];

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	c->on = false;
	zassert_ok(command(c, "move_to 50", 31));
	wait_final(c, 40);
	zassert_equal(c->state, RADIANT_ACT_STATE_NONE);
	zassert_equal(c->reason, ACT_LINK_UNANSWERED);
	zassert_equal(c->l.n.no_answer, 1u);
	zassert_equal(c->l.n.not_sent, 0u);
}

/* A command that never went out (control asked for and never granted, the
 * component gone): *lost* (ACT_LINK_NOT_SENT), not *unknown*. */
ZTEST(act_link, test_never_sent_is_lost)
{
	struct comp *c = &comps[0];

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	c->on = false;
	c->l.step = ACT_STEP_RC;          /* control to ask for again first */
	c->l.step_out = false;
	zassert_ok(command(c, "move_to 50", 32));
	wait_final(c, 40);
	zassert_equal(c->tag, 32);
	zassert_equal(c->state, RADIANT_ACT_STATE_NONE);
	zassert_equal(c->reason, ACT_LINK_NOT_SENT, "reason %u", c->reason);
	zassert_equal(c->l.n.not_sent, 1u);
	zassert_equal(c->l.n.no_answer, 0u);
}

/* The store refuses the next counter block: the command that needs it is
 * refused (lost, never sent), the record keeps the stored end, and no
 * counter of the unstored block is used. */
ZTEST(act_link, test_counter_persist_failure_refuses)
{
	struct comp *c = &comps[0];
	uint32_t end;
	uint32_t next;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	end = c->l.p.counter_end;
	c->l.ctl.counter = c->l.ctl.reserved_end; /* the block is used up */
	next = c->l.ctl.counter;
	c->persist_fails = true;
	zassert_ok(command(c, "move_to 50", 33));
	zassert_true(c->final_seen, "refused at once");
	zassert_equal(c->tag, 33);
	zassert_equal(c->state, RADIANT_ACT_STATE_NONE);
	zassert_equal(c->reason, ACT_LINK_NOT_SENT);
	zassert_equal(c->l.p.counter_end, end, "the record keeps the stored end");
	zassert_equal(c->l.ctl.counter, next, "no counter of the unstored block");
	zassert_false(c->burst, "nothing went out");
	c->persist_fails = false;
	zassert_ok(command(c, "move_to 50", 34));
	wait_final(c, 200);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED);
	zassert_true(c->stored.counter_end > next, "the new block stored");
}

/* The review's restore case: a stored pairing resumes under the session it
 * knew, but the component has no control session for the slot. Its tagged
 * *rejected: stale session* sends the link back to Request Control, and the
 * command goes once more after it, and completes. */
ZTEST(act_link, test_restored_stale_answer_requests_control)
{
	struct comp *c = &comps[0];
	struct act_pairing saved;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	saved = c->stored;
	link_start(c, &saved);
	zassert_equal(c->l.state, ACT_READY);
	zassert_equal(c->l.step, ACT_STEP_DONE, "restored straight to ready");
	c->g.core.slots[c->l.p.slot].session_active = false;
	zassert_ok(command(c, "move_to 65", 35));
	wait_final(c, 200);
	zassert_equal(c->tag, 35);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED, "state %u reason %u", c->state,
		      c->reason);
	zassert_equal(c->l.n.rejoins, 1u);
	zassert_equal(fan_state.requested, 65);
	zassert_equal(c->l.step, ACT_STEP_DONE);
}

/* The same, with the component off the air while control is asked for
 * again for longer than a burst can carry the command's age (2.52 s from
 * act_link_command()): it ends then, *unknown* (a burst of it went out),
 * and its body never reaches the radio again - not after the join either. */
ZTEST(act_link, test_rejoin_slower_than_age_ends_unknown)
{
	struct comp *c = &comps[0];
	struct act_pairing saved;
	int64_t t0;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	saved = c->stored;
	link_start(c, &saved);
	c->g.core.slots[c->l.p.slot].session_active = false;
	t0 = now;
	zassert_ok(command(c, "move_to 55", 36));
	for (int i = 0; i < 100 && c->l.n.rejoins == 0u; i++) {
		ticks(1);
	}
	zassert_equal(c->l.n.rejoins, 1u);
	c->on = false;                    /* Request Control goes unheard */
	wait_final(c, ACT_LINK_ANSWER_MS / TICK_MS);
	zassert_equal(c->tag, 36);
	zassert_equal(c->state, RADIANT_ACT_STATE_NONE);
	zassert_equal(c->reason, ACT_LINK_UNANSWERED, "it went out once: unknown");
	zassert_true(c->final_t - t0 >= 2510 && c->final_t - t0 < 2510 + 2 * TICK_MS,
		     "ended at its age, %lld ms", (long long)(c->final_t - t0));
	c->on = true;                     /* the join completes */
	c->next = now;
	ticks(40);
	zassert_equal(c->l.step, ACT_STEP_DONE);
	zassert_not_equal(fan_state.requested, 55, "the expired body never went");
	zassert_equal(c->results, 1, "one result only");
}

/* The review's probe: the radio refuses every burst. The command ends when
 * no burst can carry its age any more, *lost* (the radio never took it) -
 * not *unknown* - with nothing of it left in the queue, and once the radio
 * frees up nothing of it reaches it. */
ZTEST(act_link, test_radio_busy_command_lost_never_sent_late)
{
	struct comp *c = &comps[0];
	int64_t t0;
	int bursts;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	c->radio_busy = true;
	bursts = c->bursts;
	t0 = now;
	zassert_ok(command(c, "move_to 50", 81));
	zassert_equal(c->l.q_n, 1u, "queued");
	wait_final(c, ACT_LINK_ANSWER_MS / TICK_MS + 2);
	zassert_equal(c->tag, 81);
	zassert_equal(c->state, RADIANT_ACT_STATE_NONE);
	zassert_equal(c->reason, ACT_LINK_NOT_SENT, "never taken by the radio: lost");
	zassert_equal(c->l.n.not_sent, 1u);
	zassert_equal(c->l.n.no_answer, 0u);
	zassert_false(c->l.cmds[0].ever_sent);
	zassert_true(c->final_t - t0 < ACT_LINK_ANSWER_MS, "at its age, before the answer time");
	zassert_equal(c->final_q, 0u, "its queued burst went with the report");
	c->radio_busy = false;
	ticks(16);
	zassert_equal(c->bursts, bursts, "nothing of it reached the radio");
	zassert_not_equal(fan_state.requested, 50);
	zassert_equal(c->results, 1);
}

/* The radio takes a burst and ends it at once, over and over: what a
 * searching channel did to a command (bench 2026-12-21, B3). `on_air`:
 * whether its packets went out. Until the command's final result; returns the
 * bursts handed over. */
static int fail_at_once(struct comp *c, bool on_air)
{
	int bursts = c->bursts;

	for (int i = 0; i < ACT_LINK_ANSWER_MS / TICK_MS + 2 && !c->final_seen; i++) {
		for (int k = 0; k < 50 && c->burst; k++) {
			c->burst = false;
			if (on_air) {
				act_link_sent(&c->l, now, false);
			} else {
				act_link_unsent(&c->l, now);
			}
		}
		ticks(1);
	}
	zassert_true(c->final_seen, "no final result");
	return c->bursts - bursts;
}

/* Every transfer of a command fails with nothing on the air: one attempt a
 * period, not a spin, and it ends *lost*: it cannot have run. */
ZTEST(act_link, test_transfers_never_on_air_end_lost_without_a_spin)
{
	struct comp *c = &comps[0];
	int bursts;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	c->on = false;
	zassert_ok(command(c, "move_to 50", 91));
	zassert_true(c->burst, "handed over at once");
	bursts = 1 + fail_at_once(c, false);
	zassert_equal(c->tag, 91);
	zassert_equal(c->state, RADIANT_ACT_STATE_NONE);
	zassert_equal(c->reason, ACT_LINK_NOT_SENT, "none of it on the air: lost");
	zassert_equal(c->l.n.not_sent, 1u);
	zassert_true(bursts >= 3 && bursts <= 2520 / c->period_ms + 2, "%d attempts", bursts);
}

/* The same with packets on the air and no acknowledgement: *unknown*. One
 * attempt on the air is enough, whatever the later ones did. */
ZTEST(act_link, test_one_transfer_on_air_ends_unknown)
{
	struct comp *c = &comps[0];

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	c->on = false;
	zassert_ok(command(c, "move_to 50", 92));
	zassert_true(c->burst);
	c->burst = false;
	act_link_sent(&c->l, now, false);
	(void)fail_at_once(c, false);
	zassert_equal(c->reason, ACT_LINK_UNANSWERED, "it was on the air once: unknown");
	zassert_equal(c->l.n.not_sent, 0u);
}

/* A command that failed unsent goes again on the first message heard, not at
 * the end of its wait: the component is back. */
ZTEST(act_link, test_unsent_command_goes_when_the_component_is_heard)
{
	struct comp *c = &comps[0];

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	zassert_ok(command(c, "move_to 60", 93));
	zassert_true(c->burst);
	c->burst = false;
	act_link_unsent(&c->l, now);
	zassert_false(c->burst, "handed over again at once");
	act_link_tick(&c->l, now);
	zassert_false(c->burst, "handed over again at once");
	c->next = now;
	ticks(1);                         /* its next message, and the reply slot */
	zassert_equal(fan_state.requested, 60, "not sent in the first slot heard");
	wait_final(c, 200);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED);
}

/* The fan sink's copies of one command while the radio takes nothing: one
 * waits, and it goes once with its age when the radio is back. */
ZTEST(act_link, test_raw_copies_wait_as_one)
{
	struct comp *c = &comps[0];
	uint8_t burst[24];
	uint32_t counter;
	int bursts;
	static const uint8_t body[2] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFFu };

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	zassert_ok(radiant_act_ctl_command(&c->l.ctl, now, body, sizeof(body), 0u, burst,
					   &counter));
	c->radio_busy = true;
	bursts = c->bursts;
	for (int i = 0; i < 6; i++) {
		zassert_ok(act_link_send_raw(&c->l, burst), "copy %d", i);
	}
	zassert_equal(c->l.q_n, 1u, "%u queued", c->l.q_n);
	c->radio_busy = false;
	act_link_tick(&c->l, now);
	zassert_true(c->burst);
	zassert_ok(act_link_send_raw(&c->l, burst));
	zassert_equal(c->l.q_n, 2u, "one in the radio's hands is no copy waiting");
	zassert_equal(c->bursts, bursts + 1);
}

/* A command whose burst the radio still holds when the link gives it up
 * (its terminal never came): the report does not take the queue's head from
 * the radio - act_link_sent() still ends that transfer, and the queue and
 * the link are free after it. */
ZTEST(act_link, test_give_up_leaves_the_radios_burst)
{
	struct comp *c = &comps[0];

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	c->on = false;                    /* the transfer never ends */
	zassert_ok(command(c, "move_to 30", 83));
	zassert_true(c->burst);
	zassert_true(c->l.busy);
	wait_final(c, ACT_LINK_ANSWER_MS / TICK_MS + 2);
	zassert_equal(c->state, RADIANT_ACT_STATE_NONE);
	zassert_equal(c->reason, ACT_LINK_UNANSWERED, "the radio took it: unknown");
	zassert_equal(c->final_q, 1u, "the radio's burst stays at the head");
	zassert_true(c->l.busy);
	c->burst = false;
	act_link_sent(&c->l, now, false);
	zassert_equal(c->l.q_n, 0u, "too old to go again: dropped");
	zassert_false(c->l.busy);
	zassert_false(c->burst, "not handed over again");
	zassert_false(act_link_busy(&c->l));
}

/* The radio busy for a while, then free: the burst it is handed carries the
 * command's age so far from act_link_command() (not the 0 it was queued
 * with), so the component judges it against its maximum age (1 s by
 * default) and expires it rather than moving late. */
ZTEST(act_link, test_late_burst_carries_its_age)
{
	struct comp *c = &comps[0];
	struct radiant_act_cmd_head h;
	int64_t t0;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	c->radio_busy = true;
	t0 = now;
	zassert_ok(command(c, "move_to 40", 82));
	while (now - t0 < 1500) {
		ticks(1);
	}
	zassert_false(c->final_seen);
	zassert_false(c->l.cmds[0].ever_sent, "not taken yet");
	c->radio_busy = false;
	act_link_tick(&c->l, now);
	zassert_true(c->burst, "handed over once the radio frees up");
	zassert_true(c->l.cmds[0].ever_sent, "taken: sent from here");
	zassert_ok(radiant_act_cmd_decode(c->b, 24, &h));
	zassert_equal(h.counter, c->l.cmds[0].counter);
	zassert_true(h.age * 10 >= now - t0 - 10 && h.age * 10 <= now - t0 + 10,
		     "age %u0 ms after %lld ms", h.age, (long long)(now - t0));
	wait_final(c, 200);
	zassert_equal(c->tag, 82);
	zassert_equal(c->state, RADIANT_ACT_EXPIRED, "state %u reason %u", c->state, c->reason);
	zassert_not_equal(fan_state.requested, 40, "not moved late");
}

/* A stale-session refusal's resend after Request Control carries the
 * command's original age (section 6, as the controller's own resend), not
 * a fresh 0. */
ZTEST(act_link, test_rejoin_resend_keeps_original_age)
{
	struct comp *c = &comps[0];
	struct act_pairing saved;
	struct radiant_act_cmd_head h = { 0 };
	int64_t t0;
	int64_t sent_at = -1;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	saved = c->stored;
	link_start(c, &saved);
	c->g.core.slots[c->l.p.slot].session_active = false;
	t0 = now;
	zassert_ok(command(c, "move_to 65", 37));
	for (int i = 0; i < 200 && !c->final_seen && sent_at < 0; i++) {
		ticks(1);
		if (c->l.n.rejoins == 1u && c->l.cmds[0].used && c->l.cmds[0].sent &&
		    c->taken.counter == c->l.cmds[0].counter) {
			h = c->taken;
			sent_at = c->taken_t;
		}
	}
	zassert_true(sent_at > t0, "the resend went");
	zassert_true(h.age > 0u && h.age * 10 >= sent_at - t0 - 10 && h.age * 10 <= sent_at - t0 + 10,
		     "age %u0 ms, %lld ms after the command", h.age, (long long)(sent_at - t0));
	wait_final(c, 200);
	zassert_equal(c->tag, 37);
	TC_PRINT("rejoin resend: age %u0 ms, state %u\n", h.age, c->state);
}

static struct radiant_act_ctl_proc *proc_of(struct comp *c, uint32_t counter)
{
	for (size_t k = 0; k < RADIANT_ACT_CTL_PROCS; k++) {
		if (c->l.ctl.procs[k].used && c->l.ctl.procs[k].counter == counter) {
			return &c->l.ctl.procs[k];
		}
	}
	return NULL;
}

/* A command sent and lost on the air, then held by the controller (refused
 * *stale session* under a page 48 id not yet confirmed: the page-48
 * candidate rule). Held, it is not timed out; when the controller asks it
 * again under its own counter through io.send (the id was confirmed as the
 * one it went under), the link sends it, and its answer completes it. */
ZTEST(act_link, test_held_command_asked_again_completes)
{
	struct comp *c = &comps[0];
	struct radiant_act_ctl_proc *p;
	uint8_t out[24];
	uint32_t counter;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	c->on = false;
	zassert_ok(command(c, "move_to 45", 71));
	zassert_true(c->burst);
	c->burst = false;                 /* lost on the air, though acknowledged */
	act_link_sent(&c->l, now, true);
	counter = c->l.cmds[0].counter;
	p = proc_of(c, counter);
	zassert_not_null(p);
	p->stale = true;                  /* held */
	ticks(8);
	zassert_false(c->final_seen);
	zassert_equal(c->l.n.held, 1u);
	p->stale = false;                 /* the controller's release_one() */
	zassert_ok(radiant_act_ctl_retransmit(&c->l.ctl, now, counter, out));
	c->l.ctl.io.send(c->l.ctl.io.user, out, counter);
	act_link_tick(&c->l, now);        /* (inside act_link_hear(), its pump) */
	zassert_true(c->burst, "asked again on the link");
	zassert_false(c->final_seen);
	c->on = true;
	c->next = now;
	wait_final(c, 200);
	zassert_equal(c->tag, 71);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED, "state %u reason %u", c->state,
		      c->reason);
	zassert_equal(fan_state.requested, 45);
}

/* The same through the real controller's page-48 candidate rule: the
 * command runs but its answer is not heard, and a forged untagged *stale
 * session* refusal and a forged page 48 with another id make the controller
 * hold it (its retransmission refused, -ENOENT). The component's own page 48
 * and its tagged answer to Request Control confirm the id it went under, the
 * controller asks it again under its own counter through io.send, the link
 * sends it, and the component answers with the result it kept: completed,
 * not a false timeout. */
ZTEST(act_link, test_held_by_candidate_rule_completes)
{
	struct comp *c = &comps[0];
	struct radiant_act_ctl_proc *p;
	struct radiant_act_p33 st;
	struct radiant_act_p48 p48 = { .kind = RADIANT_ACT_KIND_FAN };
	uint8_t page[8];
	uint32_t counter;
	uint32_t sid;
	uint32_t resends;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	sid = c->l.ctl.session_id;
	c->on = false;
	zassert_ok(command(c, "move_to 25", 73));
	zassert_true(c->burst);
	c->burst = false;                 /* it runs; its answer is not heard */
	(void)eq_glue_burst(&c->g, now, 0, false, &c->b[0]);
	(void)eq_glue_burst(&c->g, now, 1, false, &c->b[8]);
	(void)eq_glue_burst(&c->g, now, 2, true, &c->b[16]);
	act_link_sent(&c->l, now, true);
	counter = c->l.cmds[0].counter;
	for (int i = 0; i < 6; i++) {     /* its tagged answers go unheard */
		struct radiant_act_tx tx;

		(void)eq_glue_slot(&c->g, now, &tx);
		now += c->period_ms;
		radiant_act_advance(&c->g.core, now);
		act_link_tick(&c->l, now);
	}
	resends = c->l.n.resends;
	memset(&st, 0, sizeof(st));
	st.state = RADIANT_ACT_REJECTED;
	st.slot = c->l.p.slot;
	st.procedure = (uint16_t)(counter & 0xFFFFu);
	st.reason = RADIANT_ACT_R_STALE_SESSION;
	st.progress = 0xFF;
	st.remaining = 0xFF;
	st.reason_class = RADIANT_ACT_CR_NONE;
	radiant_act_p33_encode(&st, page);
	act_link_hear(&c->l, now, c->devnum, page, 8u);
	p48.session_id = sid ^ 0x000101u;   /* forged */
	radiant_act_p48_encode(&p48, page);
	act_link_hear(&c->l, now, c->devnum, page, 8u);
	if (c->burst) {                      /* Request Control under it: lost */
		c->burst = false;
		act_link_sent(&c->l, now, true);
	}
	p48.session_id = sid;                /* the component's own */
	radiant_act_p48_encode(&p48, page);
	act_link_hear(&c->l, now, c->devnum, page, 8u);
	zassert_false(c->l.ctl.confirmed, "a candidate until a tagged answer");
	p = proc_of(c, counter);
	zassert_not_null(p);
	zassert_true(p->held, "held for the confirmation");
	{
		uint8_t out[24];

		zassert_equal(radiant_act_ctl_retransmit(&c->l.ctl, now, counter, out), -ENOENT);
	}
	c->on = true;
	c->next = now;
	wait_final(c, 200);
	zassert_equal(c->tag, 73);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED, "state %u reason %u (held %u)", c->state,
		      c->reason, c->l.n.held);
	zassert_equal(fan_state.requested, 25);
	zassert_true(c->l.n.resends > resends, "asked again through io.send");
}

/* Held past its answer time: kept for ACT_LINK_HOLD_MS, then *unknown*. */
ZTEST(act_link, test_held_command_kept_then_unknown)
{
	struct comp *c = &comps[0];
	struct radiant_act_ctl_proc *p;
	int64_t t0;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	c->on = false;
	zassert_ok(command(c, "move_to 45", 72));
	c->burst = false;
	act_link_sent(&c->l, now, true);
	p = proc_of(c, c->l.cmds[0].counter);
	zassert_not_null(p);
	p->stale = true;
	t0 = now;
	while (now - t0 < ACT_LINK_ANSWER_MS + 1000) {
		ticks(1);
	}
	zassert_false(c->final_seen, "held: not timed out at its answer time");
	wait_final(c, ACT_LINK_HOLD_MS / TICK_MS + 2);
	zassert_true(now - t0 >= ACT_LINK_HOLD_MS);
	zassert_equal(c->state, RADIANT_ACT_STATE_NONE);
	zassert_equal(c->reason, ACT_LINK_UNANSWERED, "it went out: unknown");
}

/* The dongle restarts: the stored pairing resumes and commands run. */
ZTEST(act_link, test_stored_pairing_resumes)
{
	struct comp *c = &comps[0];
	struct act_pairing saved;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	zassert_ok(command(c, "move_to 20", 41));
	wait_final(c, 200);
	saved = c->stored;
	zassert_true(saved.counter_end > c->l.ctl.counter - 1u, "the block before use");
	link_start(c, &saved);
	zassert_equal(c->l.state, ACT_READY);
	zassert_true(c->l.ctl.counter >= saved.counter_end, "past the stored block");
	zassert_ok(command(c, "move_to 60", 42));
	wait_final(c, 200);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED);
}

/* Page 48 has no tag: a forged session id costs no flash write, the component's own
 * new one is stored once an answer has confirmed it, and a restart before that loses
 * nothing. */
ZTEST(act_link, test_forged_page_48_wears_no_flash)
{
	struct comp *c = &comps[0];
	struct radiant_act_p48 p48 = { .kind = RADIANT_ACT_KIND_FAN };
	struct act_pairing before_it;
	struct eq_nvm_slot rec;
	uint8_t page[8];
	int stored;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	stored = c->persists;
	before_it = c->stored;
	c->on = false;
	for (uint32_t i = 1; i <= 50u; i++) {
		p48.session_id = c->g.core.session_id ^ i;
		radiant_act_p48_encode(&p48, page);
		act_link_hear(&c->l, now, c->devnum, page, 8u);
	}
	zassert_equal(c->persists, stored, "%d writes", c->persists - stored);
	c->on = true;
	c->next = now;
	ticks(60);              /* the component's own page 48, and the join */
	works(c, "move_to 25", 140);
	/* the join after each forgery writes nothing either, but for a counter block */
	for (uint32_t i = 1; i <= 10u; i++) {
		p48.session_id = c->g.core.session_id ^ i;
		radiant_act_p48_encode(&p48, page);
		act_link_hear(&c->l, now, c->devnum, page, 8u);
		ticks(60);
		zassert_equal(c->l.step, ACT_STEP_DONE);
	}
	zassert_true(c->persists - stored <= 2, "%d writes", c->persists - stored);

	/* the component restarts: its new session */
	eq_nvm_slot_pack(&c->g.core.slots[c->l.p.slot], &rec);
	comp_start(c);
	zassert_ok(eq_nvm_slot_apply(&c->g.core, c->l.p.slot, &rec));
	c->on = false;
	before_it = c->stored;
	stored = c->persists;
	p48.session_id = c->g.core.session_id;
	radiant_act_p48_encode(&p48, page);
	act_link_hear(&c->l, now, c->devnum, page, 8u);
	zassert_equal(c->persists, stored, "not confirmed yet");
	for (int pass = 0; pass < 2; pass++) {
		c->on = true;
		c->next = now;
		for (int i = 0; i < 1200 && c->stored.session_id != c->g.core.session_id;
		     i++) {
			ticks(1);
		}
		zassert_equal(c->stored.session_id, c->g.core.session_id, "stored now");
		works(c, "move_to 40", 141u + (uint32_t)pass);
		c->burst = false;
		c->frame = false;
		c->stored = before_it;          /* a restart before it was stored */
		link_start(c, &before_it);
	}
}

/* A fan-sink burst made on the link's controller and queued raw while the
 * radio is busy: the burst the radio is handed carries its age so far from
 * when it was made, not the 0 it was queued with (review aca88931 #02's
 * rule for raw bursts too). */
static uint32_t raw_burst(struct comp *c, const char *text, uint8_t burst[24])
{
	struct act_text_req r;
	uint32_t counter;

	zassert_ok(act_text_component(text, strlen(text), c->ak, 1, &r), "%s", text);
	zassert_ok(radiant_act_ctl_command(&c->l.ctl, now, r.body, r.len, 0, burst, &counter));
	return counter;
}

ZTEST(act_link, test_raw_burst_carries_its_age)
{
	struct comp *c = &comps[0];
	struct radiant_act_cmd_head h;
	uint8_t burst[24];
	uint32_t counter;
	int64_t t0;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	c->radio_busy = true;
	t0 = now;
	counter = raw_burst(c, "move_to 40", burst);
	zassert_ok(act_link_send_raw(&c->l, burst));
	zassert_equal(c->l.q_n, 1u);
	while (now - t0 < 1500) {
		ticks(1);
	}
	zassert_false(c->burst, "not taken yet");
	c->radio_busy = false;
	act_link_tick(&c->l, now);
	zassert_true(c->burst, "handed over once the radio frees up");
	zassert_ok(radiant_act_cmd_decode(c->b, 24, &h));
	zassert_equal(h.counter, counter);
	zassert_true(h.age * 10 >= now - t0 - 10 && h.age * 10 <= now - t0 + 10,
		     "age %u0 ms after %lld ms", h.age, (long long)(now - t0));
}

/* A raw burst still queued when no burst can carry its age any more (past
 * 2.52 s) never reaches the radio: it is dropped at the hand-off. */
ZTEST(act_link, test_raw_burst_past_its_age_dropped)
{
	struct comp *c = &comps[0];
	uint8_t burst[24];
	uint32_t unqueued;
	int bursts;
	int64_t t0;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	c->radio_busy = true;
	bursts = c->bursts;
	unqueued = c->l.n.unqueued;
	t0 = now;
	(void)raw_burst(c, "move_to 45", burst);
	zassert_ok(act_link_send_raw(&c->l, burst));
	while (now - t0 < 2600) {
		ticks(1);
	}
	c->radio_busy = false;
	act_link_tick(&c->l, now);
	zassert_equal(c->bursts, bursts, "nothing of it reached the radio");
	zassert_equal(c->l.q_n, 0u);
	zassert_equal(c->l.n.unqueued, unqueued + 1u);
	zassert_false(c->burst);
	ticks(16);
	zassert_not_equal(fan_state.requested, 45, "not moved late");
}

/* A raw copy of a command the controller already has a final result for
 * is dropped at the hand-off: nothing of a command reaches the radio after
 * its result. */
ZTEST(act_link, test_raw_burst_after_its_result_dropped)
{
	struct comp *c = &comps[0];
	uint8_t burst[24];
	uint32_t counter;
	bool done = false;
	int bursts;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	counter = raw_burst(c, "move_to 25", burst);
	zassert_ok(act_link_send_raw(&c->l, burst));
	for (int i = 0; i < 200 && !done; i++) {
		ticks(1);
		for (size_t k = 0; k < RADIANT_ACT_CTL_PROCS; k++) {
			const struct radiant_act_ctl_proc *p = &c->l.ctl.procs[k];

			if (p->used && p->counter == counter && p->has_result &&
			    radiant_act_state_terminal(p->state)) {
				done = true;
			}
		}
	}
	zassert_true(done, "the controller heard its result");
	zassert_equal(fan_state.requested, 25);
	ticks(4);
	bursts = c->bursts;
	zassert_ok(act_link_send_raw(&c->l, burst));
	ticks(8);
	zassert_equal(c->bursts, bursts, "not handed over after its result");
	zassert_equal(c->l.q_n, 0u);
}

/* Review d55671e7 finding 10: the component ran a command and its verified
 * completion is heard while the radio's transfer of it is still open; then
 * that transfer's event says it failed (poll_slot() hands the answers over
 * before the transfer events). The command is over: its busy head was
 * retired before the result was told, and the failed event does not hand
 * it to the radio again. */
ZTEST(act_link, test_completed_command_not_resent_on_failed_event)
{
	struct comp *c = &comps[0];
	uint32_t counter;
	int bursts;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	c->late_event = true;
	zassert_ok(command(c, "move_to 30", 84));
	zassert_true(c->burst);
	counter = c->l.cmds[0].counter;
	bursts = c->bursts;
	wait_final(c, 200);
	zassert_equal(c->late_sent, 1);
	zassert_equal(c->tag, 84);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED, "state %u", c->state);
	zassert_equal(fan_state.requested, 30);
	zassert_true(c->l.busy, "the radio's transfer is still open");
	zassert_true(c->l.head_retired, "retired before the result was told");
	zassert_equal(c->final_q, 1u, "only the radio's transfer is left");
	zassert_equal(c->l.q[c->l.q_head].counter, counter);
	act_link_sent(&c->l, now, false);
	zassert_false(c->burst, "not handed to the radio again");
	zassert_equal(c->bursts, bursts);
	zassert_equal(c->l.q_n, 0u);
	zassert_false(c->l.busy);
	c->late_event = false;
	ticks(16);
	zassert_equal(c->bursts, bursts, "nothing of it later either");
	zassert_equal(c->state, RADIANT_ACT_COMPLETED);
}

/* Finding 10 for the join: the Request Control a new session asks for is
 * answered while its transfer is still open, then the transfer's event
 * says it failed. The join is done; the Request Control is not sent
 * again. */
ZTEST(act_link, test_join_request_control_not_resent_on_failed_event)
{
	struct comp *c = &comps[0];
	struct eq_nvm_slot rec;
	uint8_t s;
	int bursts;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	s = c->l.p.slot;
	eq_nvm_slot_pack(&c->g.core.slots[s], &rec);
	comp_start(c);                     /* back, with a new session id */
	zassert_ok(eq_nvm_slot_apply(&c->g.core, s, &rec));
	c->next = now;
	c->late_event = true;
	for (int i = 0; i < 200 && !(c->late_sent == 1 && c->l.step == ACT_STEP_DONE); i++) {
		ticks(1);
	}
	zassert_equal(c->late_sent, 1, "Request Control delivered");
	zassert_equal(c->l.step, ACT_STEP_DONE, "answered: joined");
	zassert_true(c->l.busy, "its transfer is still open");
	bursts = c->bursts;
	act_link_sent(&c->l, now, false);
	zassert_false(c->burst, "not handed to the radio again");
	zassert_equal(c->bursts, bursts);
	zassert_equal(c->l.q_n, 0u);
	c->late_event = false;
	ticks(16);
	zassert_equal(c->bursts, bursts);
	zassert_ok(command(c, "move_to 45", 86));
	wait_final(c, 200);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED, "state %u reason %u", c->state,
		      c->reason);
}

/* Forgetting the pairing ends what was outstanding with no answer; a
 * result callback that asks for a command from inside that report finds the
 * link unpaired, and no command is left behind the pairing. */
ZTEST(act_link, test_forget_result_callback_cannot_leave_a_command)
{
	struct comp *c = &comps[0];
	struct act_text_req r;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	c->on = false;                    /* nothing answers */
	zassert_ok(command(c, "move_to 50", 91));
	zassert_ok(act_text_component("move_to 60", 10, c->ak, 1, &r));
	memcpy(c->again_body, r.body, r.len);
	c->again_len = (uint8_t)r.len;
	c->again_rc = 1;
	c->again = true;
	act_link_forget(&c->l);
	zassert_true(c->final_seen);
	zassert_equal(c->tag, 91);
	zassert_equal(c->state, RADIANT_ACT_STATE_NONE);
	zassert_equal(c->again_rc, -ENOTCONN, "asked from the report: %d", c->again_rc);
	for (uint8_t i = 0; i < ACT_LINK_CMDS; i++) {
		zassert_false(c->l.cmds[i].used, "command %u left behind", i);
	}
	zassert_equal(c->l.q_n, 0u);
	zassert_false(act_link_busy(&c->l));
	zassert_equal(c->l.state, ACT_UNPAIRED);
}

/* Not paired: refused before the radio. */
ZTEST(act_link, test_unpaired_refused)
{
	uint8_t body[2] = { RADIANT_ACT_OP_STOP, 0xFF };

	zassert_equal(act_link_command(&comps[0].l, now, body, 2, 1), -ENOTCONN);
	zassert_equal(act_link_command(&comps[0].l, now, body, 0, 1), -EINVAL);
	zassert_false(act_link_busy(&comps[0].l));
}

/* ── Pairing again (28.1.6) ─────────────────────────────────────────────── */

static void repair_open(struct comp *c, bool window)
{
	uint8_t scalar[32];

	for (int i = 0; i < 32; i++) {
		scalar[i] = (uint8_t)rnd(NULL, 8);
	}
	if (window) {
		zassert_ok(radiant_act_open_window(&c->g.core, now, RADIANT_ACT_WINDOW_APP,
						   RADIANT_ACT_LOCAL));
	}
	zassert_ok(act_link_pair(&c->l, now, c->k->kind, scalar, c->g.core.device_type,
				 (uint16_t)(c->period_ms * 32768 / 1000),
				 RADIANT_ACT_ROLE_HEAD_UNIT));
}

static int slots_used(const struct comp *c)
{
	int n = 0;

	for (uint8_t i = 0; i < c->g.core.cfg.table_size; i++) {
		n += c->g.core.slots[i].used ? 1 : 0;
	}
	return n;
}

/* Another controller's slot, taken without the dongle. */
static void foreign_slot(struct comp *c, uint8_t fill)
{
	uint8_t key[16];
	int s;

	memset(key, fill, sizeof(key));
	zassert_ok(radiant_act_open_window(&c->g.core, now, RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	s = radiant_act_pair_radiant(&c->g.core, now, key, RADIANT_ACT_ROUTE_WINDOW, 0xFFu,
				     false);
	zassert_true(s >= 0, "no slot (%d)", s);
}

static void works(struct comp *c, const char *text, uint32_t tag)
{
	zassert_equal(c->l.state, ACT_READY, "state %d", c->l.state);
	zassert_ok(command(c, text, tag));
	wait_final(c, 200);
	zassert_equal(c->state, RADIANT_ACT_COMPLETED, "state %u reason %u", c->state,
		      c->reason);
}

/* Paired again more often than the table has slots: one slot is held each
 * time, the newest, and its role is the one asked for (bench 2026-12-22:
 * four pairings left four head units, until the table was full). */
ZTEST(act_link, test_pair_again_removes_the_old_slot)
{
	struct comp *c = &comps[0];

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	for (uint32_t i = 0; i < 10u; i++) {
		repair_open(c, true);
		run_pairing(c, 2400);
		zassert_equal(c->l.state, ACT_READY, "pairing %u: state %d", i, c->l.state);
		zassert_false(c->l.pair_failed);
		zassert_equal(slots_used(c), 1, "pairing %u: %d slots", i, slots_used(c));
		zassert_equal(c->g.core.slots[c->l.p.slot].role, RADIANT_ACT_ROLE_HEAD_UNIT);
		zassert_mem_equal(c->stored.k_slot, c->l.p.k_slot, 16, "the new one stored");
		zassert_false(c->stored_old.valid, "nothing left to remove");
		works(c, (i & 1u) != 0u ? "move_to 40" : "move_to 20", 100u + i);
	}
	zassert_equal(c->l.n.old_removed, 10u);
	zassert_equal(c->l.n.old_left, 0u);
}

/* The old slot is still there, and the new pairing stored, when the removal
 * goes out: never a moment without a stored, working pairing. */
ZTEST(act_link, test_pair_again_new_slot_stored_first)
{
	struct comp *c = &comps[0];
	uint8_t old_slot;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	old_slot = c->l.p.slot;
	repair_open(c, true);
	zassert_true(c->stored.valid, "the old pairing stays stored");
	for (int i = 0; i < 2400 && c->l.step != ACT_STEP_OLD_RC; i++) {
		zassert_equal(c->stored.slot, old_slot);
		ticks(1);
	}
	zassert_equal(c->l.step, ACT_STEP_OLD_RC);
	zassert_true(c->g.core.slots[old_slot].used, "not removed yet");
	zassert_true(c->stored.valid);
	zassert_not_equal(c->stored.slot, old_slot, "the new one is stored");
	zassert_false(c->g.core.slots[c->stored.slot].pending, "and confirmed");
	zassert_true(c->stored_old.valid, "the old one beside it");
	zassert_equal(c->stored_old.slot, old_slot);
}

/* A restart between the two: the stored records finish the removal and the
 * role. */
ZTEST(act_link, test_pair_again_restart_resumes_the_removal)
{
	struct comp *c = &comps[0];
	struct act_pairing saved;
	struct act_pairing saved_old;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	repair_open(c, true);
	for (int i = 0; i < 2400 && !c->stored_old.valid; i++) {
		ticks(1);
	}
	zassert_true(c->stored_old.valid);
	saved = c->stored;
	saved_old = c->stored_old;
	c->burst = false;               /* the dongle's radio is gone with it */
	c->frame = false;
	link_restart(c, &saved, &saved_old);
	run_pairing(c, 400);
	zassert_equal(c->l.step, ACT_STEP_DONE);
	zassert_equal(slots_used(c), 1, "%d slots", slots_used(c));
	zassert_equal(c->g.core.slots[c->l.p.slot].role, RADIANT_ACT_ROLE_HEAD_UNIT);
	zassert_false(c->stored_old.valid);
	works(c, "move_to 30", 120);
}

/* No window opens: the pairing times out and the link is back on the slot it
 * had, in RAM and in the store. A restart half way comes back to it too. */
ZTEST(act_link, test_pair_again_timeout_keeps_the_old_link)
{
	struct comp *c = &comps[0];
	uint8_t key[16];
	struct act_pairing saved;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	memcpy(key, c->l.p.k_slot, sizeof(key));
	repair_open(c, false);
	ticks(40);
	zassert_equal(c->l.state, ACT_PAIRING);
	saved = c->stored;
	run_pairing(c, 400);
	zassert_true(c->l.pair_failed);
	zassert_mem_equal(c->l.p.k_slot, key, 16);
	works(c, "move_to 40", 130);
	zassert_equal(slots_used(c), 1);
	link_start(c, &saved);
	works(c, "move_to 20", 131);
}

/* A full table: the old slot makes the room, and only that one goes. */
ZTEST(act_link, test_pair_again_full_table)
{
	struct comp *c = &comps[0];

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	for (uint8_t i = 1; i < c->g.core.cfg.table_size; i++) {
		foreign_slot(c, i);
	}
	zassert_equal(radiant_act_room_for(&c->g.core, RADIANT_ACT_ROLE_CONFIG_APP), 0u);
	repair_open(c, true);
	run_pairing(c, 2400);
	zassert_false(c->l.pair_failed);
	zassert_equal(slots_used(c), c->g.core.cfg.table_size);
	zassert_equal(c->l.n.old_removed, 1u);
	works(c, "move_to 40", 140);
}

/* A full table where the old slot may not make room (a gear changer keeps
 * some by role): it stays, the pairing fails with the reason, and the link
 * works as before. */
ZTEST(act_link, test_pair_again_full_table_keeps_the_old_link)
{
	struct comp *c = &comps[0];
	uint8_t slot_was;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	slot_was = c->l.p.slot;
	for (uint8_t i = 1; i < c->g.core.cfg.table_size; i++) {
		foreign_slot(c, i);
	}
	c->l.p.kind = RADIANT_ACT_KIND_GEAR_CHANGER;
	repair_open(c, true);
	run_pairing(c, 2400);
	zassert_true(c->l.pair_failed);
	zassert_equal(c->l.pair_reason, RADIANT_ACT_R_CONTROLLERS_FULL);
	zassert_equal(c->l.p.slot, slot_was);
	works(c, "move_to 40", 150);
}

/* The old slot is gone and another controller has it (removed by an app):
 * no answer to the old key, bounded, the new link stands and the other
 * controller's slot is not touched. */
ZTEST(act_link, test_pair_again_old_slot_no_longer_ours)
{
	struct comp *c = &comps[0];
	uint8_t other;

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	repair_open(c, true);
	for (int i = 0; i < 2400 && c->l.state != ACT_JOINING; i++) {
		ticks(1);
	}
	zassert_equal(c->l.state, ACT_JOINING);
	/* the table's entry under the old slot, now under another key */
	other = c->l.old.slot;
	memset(c->g.core.slots[other].k_slot, 0xA5, 16);
	zassert_ok(radiant_act_k_sess(c->g.core.slots[other].k_slot, c->g.core.session_id,
				      c->devnum, &c->g.core.slots[other].k_sess));
	run_pairing(c, 400);
	zassert_false(c->l.pair_failed);
	zassert_true(c->g.core.slots[other].used, "not ours: left alone");
	zassert_equal(c->l.n.old_left, 1u);
	zassert_false(c->stored_old.valid);
	works(c, "move_to 40", 160);
}

/* The removal ran and its answer was lost: the new link comes up all the
 * same. */
ZTEST(act_link, test_pair_again_removal_answer_lost)
{
	struct comp *c = &comps[0];

	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	repair_open(c, true);
	for (int i = 0; i < 2400 && c->l.step != ACT_STEP_OLD_REMOVE; i++) {
		ticks(1);
	}
	zassert_equal(c->l.step, ACT_STEP_OLD_REMOVE);
	c->lose_tagged = 1;
	run_pairing(c, 400);
	zassert_equal(c->tagged_lost, 1);
	zassert_equal(slots_used(c), 1);
	works(c, "move_to 40", 170);
}

/* X_AUTH: the removal rotates the broadcast root (28.2.5), and the link ends
 * with the new one, not the one its first Request Control brought. */
ZTEST(act_link, test_pair_again_takes_the_rotated_root)
{
	struct comp *c = &comps[0];
	uint32_t generation;

	c->x_auth = true;
	comp_start(c);
	pair(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	for (int i = 0; i < 400 && c->l.pairer_on; i++) {
		ticks(1);
	}
	zassert_true(c->l.p.has_root);
	generation = c->g.core.s28.generation;
	zassert_equal(c->l.p.generation, generation);
	repair_open(c, true);
	run_pairing(c, 2400);
	zassert_equal(c->l.state, ACT_READY);
	for (int i = 0; i < 400 && c->l.pairer_on; i++) {
		ticks(1);
	}
	zassert_equal(c->g.core.s28.generation, generation + 1u, "one removal, one rotation");
	zassert_equal(c->l.p.generation, generation + 1u);
	zassert_mem_equal(c->stored.k_bcast, c->g.core.s28.k_bcast, 16);
}

/* ── The coordinator over the links ─────────────────────────────────────── */

#define MISSING_UUID 0xDEADu

static int coord_send(void *user, uint64_t uuid, const uint8_t *body, size_t len, uint32_t tag)
{
	(void)user;
	for (int k = 0; k < 2; k++) {
		if (comps[k].k != NULL && uuid == (uint64_t)comps[k].devnum) {
			return act_link_command(&comps[k].l, now, body, len, tag);
		}
	}
	return -ENOTCONN;
}

static struct {
	int n;
	bool final;
} outcome;

static void coord_outcome(void *user, uint8_t group, const struct act_coord_group *g,
			  bool final)
{
	(void)user;
	(void)group;
	(void)g;
	outcome.n++;
	outcome.final = final;
}

static const struct act_kind *kind_of(void *user, uint64_t uuid)
{
	(void)user;
	return uuid == 0x6201u ? &act_kind_fan : uuid == 0x6601u ? &act_kind_strength : NULL;
}

/* A preset over a fan and a strength device, with a third configured
 * member that is not there: each member's outcome, and *partially
 * completed* for the group, never *completed* over the missing one. */
ZTEST(act_link, test_group_preset_two_kinds_member_missing)
{
	static const struct act_coord_io io = { .send = coord_send, .outcome = coord_outcome };
	static const char preset[] = "preset 0 0000000000006201=move_to 50;"
				     "0000000000006601=start_set 8;0000000000000000dead=stop";
	const uint64_t members[3] = { 0x6201u, 0x6601u, MISSING_UUID };
	struct act_text_req r;
	struct act_coord_group *g;
	char json[512];

	comps[1].k = &strength_kind;
	comps[1].ak = &act_kind_strength;
	comps[1].devnum = 0x6601u;
	comps[1].period_ms = 125;
	comps[1].next = now;
	comp_start(&comps[1]);
	link_start(&comps[1], NULL);
	pair(&comps[0], RADIANT_ACT_ROLE_COORDINATOR);
	/* strength's own commands are configuration class: a head unit, not
	 * a bike coordinator (strength 7.6) */
	pair(&comps[1], RADIANT_ACT_ROLE_HEAD_UNIT);

	act_coord_init(&coord, &io);
	memset(&outcome, 0, sizeof(outcome));
	zassert_ok(act_coord_set_members(&coord, 0, members, 3));
	g = &coord.g[0];
	/* the third item names a uuid of 20 digits: refused whole */
	zassert_equal(act_text_group(preset, sizeof(preset) - 1u, g, kind_of, NULL, 1, &r),
		      -EINVAL);
	zassert_ok(act_text_group("preset 0 0000000000006201=move_to 50;"
				  "0000000000006601=start_set 8;000000000000dead=stop",
				  strlen("preset 0 0000000000006201=move_to 50;"
					 "0000000000006601=start_set 8;000000000000dead=stop"),
				  g, kind_of, NULL, 1, &r));
	for (uint8_t i = 0; i < g->n; i++) {
		zassert_ok(act_coord_set_preset(&coord, 0, r.preset, i, r.bodies[i].body,
						r.bodies[i].len));
	}
	zassert_ok(act_coord_apply(&coord, 0, 0));
	zassert_equal(g->m[2].reason, RADIANT_ACT_R_MEMBER_MISSING, "not there: at once");
	for (int i = 0; i < 400 && !outcome.final; i++) {
		ticks(1);
	}
	zassert_true(outcome.final);
	zassert_equal(g->m[0].state, RADIANT_ACT_COMPLETED, "fan %u/%u", g->m[0].state,
		      g->m[0].reason);
	zassert_equal(g->m[1].state, RADIANT_ACT_COMPLETED, "strength %u/%u", g->m[1].state,
		      g->m[1].reason);
	zassert_equal(g->state, RADIANT_ACT_PARTIAL);
	zassert_true(act_coord_outcome_json(0, g, true, json, sizeof(json)) > 0);
	zassert_not_null(strstr(json, "\"uuid\":\"000000000000dead\",\"state\":\"failed\","
				      "\"reason\":\"member_missing\""), "%s", json);
	zassert_true(outcome.n >= 2, "progress before the end");
	zassert_equal(fan_state.requested, 50);
}

/* On the tracked channel the candidate is the master offering the window:
 * its page 60 frame 0 names it and is matched at once. Key frames heard
 * first, and two lost frame 0s (4 s at the fan's 4 Hz, past the 2.5 s a
 * named candidate has to show one), do not exclude the channel's only
 * master: the bench's coordinator pairing on 2026-12-20 that never
 * completed while the PC's did. */
ZTEST(act_link, test_window_frame_names_candidate)
{
	struct comp *c = &comps[0];

	zassert_ok(radiant_act_open_window(&c->g.core, now, RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	ticks(3);              /* into the window: a key frame comes before frame 0 */
	pair_open(c, RADIANT_ACT_ROLE_COORDINATOR);
	c->lose_frame0 = 2;
	for (int i = 0; i < 400 && c->lose_frame0 > 0; i++) {
		ticks(1);
	}
	zassert_equal(c->frame0_lost, 2);
	zassert_equal(c->l.pairer.state, RADIANT_ACT_PAIRER_SEARCHING,
		      "a key frame named no candidate (state %d)", c->l.pairer.state);
	zassert_equal(c->l.pairer.n_exclude, 0u, "nothing excluded");
	run_pairing(c, 2400);
	zassert_equal(c->l.state, ACT_READY, "state %d", c->l.state);
	zassert_equal(c->l.step, ACT_STEP_DONE);
	zassert_equal(c->l.p.devnum, c->devnum);
	zassert_equal(c->g.core.slots[c->l.p.slot].role, RADIANT_ACT_ROLE_COORDINATOR);
}

/* A remote window is not the app window this pairer wants: it names no
 * candidate, so the app window opened next still pairs. */
ZTEST(act_link, test_other_window_names_no_candidate)
{
	struct comp *c = &comps[0];

	zassert_ok(radiant_act_open_window(&c->g.core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	pair_open(c, RADIANT_ACT_ROLE_HEAD_UNIT);
	ticks(40);             /* 5 s: two and more remote frame 0s heard */
	zassert_equal(c->l.pairer.state, RADIANT_ACT_PAIRER_SEARCHING, "state %d",
		      c->l.pairer.state);
	zassert_equal(c->l.pairer.n_exclude, 0u, "nothing excluded");
	zassert_equal(c->l.state, ACT_PAIRING);
	zassert_ok(radiant_act_open_window(&c->g.core, now, RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	run_pairing(c, 2400);
	zassert_equal(c->l.state, ACT_READY, "state %d", c->l.state);
	zassert_equal(c->l.step, ACT_STEP_DONE);
}
