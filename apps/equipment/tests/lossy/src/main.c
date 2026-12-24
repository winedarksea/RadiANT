/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/equipment/tests/lossy - how long a pairing, the join and a grouping take when the
 * room loses frames, and what one lost answer costs.
 *
 * A gear changer on the standby grid at its awake rate, and a controller at 273 counts:
 * a lever (apps/remote's rm_link.c), or a rear (src/eq_gpair.c) that groups with a front.
 * Slot k begins at k * 8.3313 ms:
 *   - the payload of slot k + 1 is loaded at slot k's beacon, before the reply to it;
 *   - a controller's reply goes in the slot after the message its host has just heard;
 *   - every frame is lost by itself, in each direction with the same probability, and so
 *     is every acknowledgement;
 *   - a tagged answer is a burst of two packets, each sent once: a component beside
 *     Bluetooth has no second try inside a burst (radiant_transfer.h, MPSL builds). The
 *     controller has it when both packets arrived and the first was acknowledged; the
 *     component learns of any packet not acknowledged, and loses the next slot;
 *   - a lever's command is a burst of three packets with up to six tries each, a rear's
 *     (beside Bluetooth) with one; what does not fit in the slot takes the next beacons;
 *   - the Bluetooth scan of the window takes 30 ms of every 300: no beacon then.
 * The search is not simulated: the times start at the first message heard.
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md 13, 14, 28.1;
 * docs/radiant-shifting.md 3.6.1).
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_core.h>
#include <radiant/radiant_act_shifting.h>
#include <radiant/radiant_profile_actuator.h>

#include "eq_gpair.h"
#include "rm_link.h"

#define DEVNUM  0x5151u
#define SLOT_NS 8331298LL    /* 273 / 32768 s */
#define SEEDS   300u

static struct {
	struct radiant_act_core core;
	struct radiant_act_shifting gc;
	struct radiant_act_shifting_config sc;
	struct radiant_act_config cfg;
} comp;
static struct rm_link l;
static struct eq_gpair gp;
static uint32_t rng;            /* the protocol's */
static uint32_t dice;           /* the air's */
static int64_t now;

/* The controller under test: as in tests/grid. */
struct listener {
	void (*hear)(const uint8_t *data, size_t len);
	uint8_t (*take)(uint8_t out[24]);
	void (*sent)(bool ok);
	void (*tick)(void);
	uint8_t tries;          /* of a packet of its bursts */
};
static const struct listener *who;

static struct {
	uint32_t k;
	uint32_t busy;          /* slots a transfer still covers */
	bool failed;            /* it was the component's, and failed */
	uint8_t loss;           /* %, of every frame, each way */
	bool scan;
	struct radiant_act_tx tx;
	uint8_t reply[24];
	uint8_t reply_len;
	int hear_tagged;        /* after so many tagged answers, */
	int lose_tagged;        /* so many more go unheard */
	uint32_t commands;      /* bursts that arrived */
	uint8_t last[24];
	uint8_t answer[16];     /* the last tagged answer, heard or not */
	bool refuse;            /* the lever's radio takes nothing */
	int64_t deaf_until;     /* the component hears no reply before this */
	int64_t input_t;        /* when a press or a release arrived */
	uint32_t last_counter;
	uint32_t counters;      /* the different counters of them */
	uint32_t again;         /* and those that came before */
	uint8_t max_age;        /* the highest age so far in them */
} air;

static uint32_t step(uint32_t *s)
{
	*s ^= *s << 13;
	*s ^= *s >> 17;
	*s ^= *s << 5;
	return *s;
}

static uint32_t rnd(void *user, uint8_t bits)
{
	(void)user;
	(void)step(&rng);
	return bits >= 32 ? rng : (rng & ((1u << bits) - 1u));
}

static bool arrives(void)
{
	return step(&dice) % 100u >= air.loss;
}

static void scalar(uint8_t out[32])
{
	for (int i = 0; i < 32; i++) {
		out[i] = (uint8_t)rnd(NULL, 8);
	}
}

/* ── The component ──────────────────────────────────────────────────────── */

static void load(void)
{
	radiant_act_advance(&comp.core, now);
	radiant_act_radiant_slot(&comp.core, now, &air.tx);
}

static void start(uint32_t seed, uint8_t loss, bool scan, uint8_t type)
{
	static const struct radiant_act_io io = { .random = rnd };

	rng = 0x13579BDFu + seed * 0x01000193u;
	dice = 0x2468ACE1u + seed * 0x9E3779B1u;
	dice += dice == 0u;
	now = 1000;
	memset(&comp, 0, sizeof(comp));
	memset(&air, 0, sizeof(air));
	air.loss = loss;
	air.scan = scan;
	radiant_act_shifting_config_defaults(&comp.sc);
	comp.sc.type = type;
	if (type == RADIANT_ACT_SHIFTING_FRONT) {
		comp.sc.max_gears = 2;
		comp.sc.gear_count = 2;
		comp.sc.trim_steps = 3;
		comp.sc.accepts_routed = true;
	} else {
		comp.sc.gear_count = 12;
		comp.sc.gear = 4;
		comp.sc.primary = true;
		comp.sc.max_per_command = 3;
	}
	zassert_ok(radiant_act_shifting_init(&comp.gc, &comp.sc));
	radiant_act_config_defaults(&comp.cfg, RADIANT_ACT_KIND_GEAR_CHANGER);
	radiant_act_shifting_configure(&comp.sc, &comp.cfg);
	comp.cfg.devnum = DEVNUM;
	comp.cfg.has_radiant = true;
	zassert_ok(radiant_act_core_init(&comp.core, &comp.cfg, &radiant_act_shifting_ops,
					 &comp.gc, &io, now));
	radiant_act_shifting_start(&comp.core);
	load();
}

/* ── The air ────────────────────────────────────────────────────────────── */

static int64_t t_of(uint32_t k)
{
	return 1000 + (int64_t)k * SLOT_NS / 1000000;
}

static void note_command(const uint8_t b[24])
{
	uint32_t counter = (uint32_t)b[3] | (uint32_t)b[4] << 8 | (uint32_t)b[5] << 16 |
			   (uint32_t)b[6] << 24;

	air.commands++;
	if (counter > air.last_counter) {
		air.last_counter = counter;
		air.counters++;
		memcpy(air.last, b, 24);
	} else {
		air.again++;
		/* the age and the tag over it alone may differ */
		if (counter == air.last_counter) {
			zassert_mem_equal(air.last, b, 7, "a counter for other bytes");
			zassert_mem_equal(&air.last[8], &b[8], 8, "a counter for other bytes");
		}
	}
	air.max_age = MAX(air.max_age, b[7]);
}

/* The controller's reply to the beacon at `t`. */
static void reply(int64_t t)
{
	uint8_t n = air.reply_len;
	bool there;             /* the component has all of it */
	bool ok;                /* and the controller knows */

	air.reply_len = 0u;
	if (t < air.deaf_until) {
		air.busy = n == 24u ? 1u : 0u;
		now = t + 7;
		who->sent(false);
		return;
	}
	if (n == 8u) {
		now = t + 3;
		there = arrives();
		ok = there && arrives();
	} else {
		uint32_t us = 2190u;
		uint8_t got = 0u;

		ok = true;
		for (int i = 0; i < 3 && ok; i++) {
			bool have = false;

			ok = false;
			for (uint8_t k = 0; k < who->tries && !ok; k++) {
				bool here = arrives();

				us += 3100u;
				have = have || here;
				ok = here && arrives();
			}
			got += have ? 1u : 0u;
		}
		there = got == 3u;
		air.busy = us / (uint32_t)(SLOT_NS / 1000);
		now = t + us / 1000u;
	}
	if (there) {
		if (n == 24u) {
			note_command(air.reply);
		} else if (air.reply[0] == RADIANT_ACT_PAGE_INPUT) {
			air.input_t = now;
		}
		(void)radiant_act_radiant_receive(&comp.core, now, air.reply, n);
	}
	who->sent(ok);
}

static void tagged(int64_t t)
{
	uint8_t buf[16];
	bool first = arrives() && arrives();
	bool second = first && arrives();
	bool ok = second && arrives();

	memcpy(buf, air.tx.packets[0], 8);
	memcpy(&buf[8], air.tx.packets[1], 8);
	memcpy(air.answer, buf, 16);
	if (air.hear_tagged != 0) {
		air.hear_tagged -= second ? 1 : 0;
	} else if (air.lose_tagged != 0) {
		air.lose_tagged--;
		second = false;
		ok = false;
	}
	if (ok) {
		load();
	} else {
		air.busy = 1u;
		air.failed = true;
	}
	if (second) {
		now = t + 7;
		who->hear(buf, 16u);
		if (air.reply_len == 0u) {
			air.reply_len = who->take(air.reply);
		}
	}
}

static void slot(void)
{
	int64_t t;
	uint8_t buf[8];

	air.k++;
	t = t_of(air.k);
	now = t;
	if (air.busy != 0u) {
		if (--air.busy == 0u && air.failed) {
			air.failed = false;
			now = t + 7;
			(void)radiant_act_tagged_failed(&comp.core, &air.tx);
			load();
		}
	} else if (air.scan && (t % 300) < 30) {
		radiant_act_advance(&comp.core, now); /* the payload loaded stays */
	} else if (air.tx.npackets == 2u) {
		tagged(t);
	} else {
		bool heard = air.tx.npackets != 0u && arrives();

		memcpy(buf, air.tx.packets[0], 8);
		load();                 /* slot k + 1, before the reply to k */
		if (heard) {
			if (air.reply_len != 0u) {
				reply(t);
			}
			now = MAX(now, t + 1);
			who->hear(buf, 8u);
			if (air.reply_len == 0u) {
				air.reply_len = who->take(air.reply);
			}
		}
	}
	who->tick();
}

/* ── The lever ──────────────────────────────────────────────────────────── */

static uint8_t lever_out[24];
static uint8_t lever_len;

static int lever_send(const uint8_t *data, uint8_t n)
{
	if (lever_len != 0u || air.refuse) {
		return -EBUSY;
	}
	memcpy(lever_out, data, n);
	lever_len = n;
	return 0;
}

static int lever_frame(void *user, const uint8_t frame[8])
{
	(void)user;
	return lever_send(frame, 8u);
}

static int lever_burst(void *user, const uint8_t burst[24])
{
	(void)user;
	return lever_send(burst, 24u);
}

static void lever_hear(const uint8_t *data, size_t len)
{
	rm_link_hear(&l, now, DEVNUM, data, len);
}

static uint8_t lever_take(uint8_t out[24])
{
	uint8_t n = lever_len;

	memcpy(out, lever_out, n);
	return n;
}

static void lever_sent(bool ok)
{
	lever_len = 0u;
	rm_link_sent(&l, now, ok);
}

static void lever_tick(void)
{
	rm_link_tick(&l, now);
}

static const struct listener LEVER = {
	.hear = lever_hear, .take = lever_take, .sent = lever_sent, .tick = lever_tick,
	.tries = 6u,
};
static const struct rm_io RM_IO = {
	.send_frame = lever_frame, .send_burst = lever_burst,
};
static const struct rm_control CONTROLS[] = {
	{ 0u, RADIANT_ACT_SHIFTING_FN_HARDER },
	{ 1u, RADIANT_ACT_SHIFTING_FN_EASIER },
};

/* The window opens, and the controller's channel up to 4 s (a round of page 60) later. */
static void window(uint8_t kind)
{
	uint32_t wait = rnd(NULL, 9) % 480u;

	zassert_ok(radiant_act_open_window(&comp.core, now, kind, RADIANT_ACT_LOCAL));
	for (uint32_t i = 0; i < wait; i++) {
		air.k++;
		now = t_of(air.k);
		load();
	}
}

/* Until the lever has the slot: it joins next. */
static int64_t lever_exchange(void)
{
	uint8_t s[32];
	int64_t t0;

	who = &LEVER;
	lever_len = 0u;
	window(RADIANT_ACT_WINDOW_REMOTE);
	scalar(s);
	rm_link_init(&l, &RM_IO, CONTROLS, ARRAY_SIZE(CONTROLS), 1u, 0xC0FFEE01u, NULL);
	zassert_ok(rm_link_pair(&l, now, RADIANT_ACT_WINDOW_REMOTE, 0u, s,
				comp.core.device_type, 8190u));
	zassert_true(rm_link_candidate(&l, now, DEVNUM));
	t0 = now;
	while (now - t0 < 60000 && l.state == RM_PAIRING) {
		slot();
	}
	return now - t0;
}

static int64_t lever_join(void)
{
	int64_t t0 = now;

	while (now - t0 < 60000 && l.state == RM_JOINING) {
		slot();
	}
	return now - t0;
}

/* ── The rear ───────────────────────────────────────────────────────────── */

static void rear_hear(const uint8_t *data, size_t len)
{
	if (eq_gpair_searching(&gp) && !eq_gpair_candidate(&gp, now, DEVNUM)) {
		return;
	}
	eq_gpair_hear(&gp, now, DEVNUM, data, len);
}

static uint8_t rear_take(uint8_t out[24])
{
	return eq_gpair_take(&gp, now, out);
}

static void rear_sent(bool ok)
{
	eq_gpair_sent(&gp, now, ok);
}

static void rear_tick(void)
{
	(void)eq_gpair_tick(&gp, now);
}

static const struct listener REAR = {
	.hear = rear_hear, .take = rear_take, .sent = rear_sent, .tick = rear_tick,
	.tries = 1u,
};

/* ── The figures ────────────────────────────────────────────────────────── */

struct figures {
	int32_t v[SEEDS];
	uint32_t n;
	uint32_t bad;
};

static int by_size(const void *a, const void *b)
{
	return *(const int32_t *)a - *(const int32_t *)b;
}

static void note(struct figures *f, int64_t v)
{
	f->v[f->n++] = (int32_t)v;
}

static int32_t at(struct figures *f, uint32_t percent)
{
	return f->n == 0u ? 0 : f->v[(f->n - 1u) * percent / 100u];
}

static void say(const char *what, uint8_t loss, struct figures *f)
{
	qsort(f->v, f->n, sizeof(f->v[0]), by_size);
	printk("  %-9s %2u %%: %3u of %3u, median %5d, p90 %5d, max %5d ms\n", what, loss,
	       f->n, f->n + f->bad, at(f, 50), at(f, 90), at(f, 100));
}

static const uint8_t LOSS[] = { 0, 10, 20, 30 };

/* What the figures may be, ms: a quarter to a half above those of 2026-12-24. */
struct bound {
	int32_t median;
	int32_t p90;
};

static void within(struct figures *f, uint8_t loss, const struct bound *b)
{
	zassert_true(at(f, 50) <= b->median, "%u %%: median %d ms", loss, at(f, 50));
	zassert_true(at(f, 90) <= b->p90, "%u %%: p90 %d ms", loss, at(f, 90));
}

ZTEST_SUITE(eq_lossy, NULL, NULL, NULL, NULL, NULL);

ZTEST(eq_lossy, test_a_lever_pairs_and_joins)
{
	static const struct bound KEYS = { 5600, 6000 };
	static const struct bound JOIN[] = { { 400, 400 }, { 900, 2300 }, { 2500, 5000 },
					     { 5500, 9500 } };
	static struct figures keys, join, total;

	for (uint8_t i = 0; i < ARRAY_SIZE(LOSS); i++) {
		uint32_t commands = 0;
		uint32_t early = 0;     /* failed before it had a slot */

		keys = join = total = (struct figures){ 0 };
		for (uint32_t s = 0; s < SEEDS; s++) {
			int64_t a, b;

			start(s, LOSS[i], true, RADIANT_ACT_SHIFTING_REAR);
			a = lever_exchange();
			early += l.state == RM_JOINING ? 0u : 1u;
			b = l.state == RM_JOINING ? lever_join() : 0;
			if (l.state != RM_READY) {
				total.bad++;
				keys.bad++;
				join.bad++;
				continue;
			}
			note(&keys, a);
			note(&join, b);
			note(&total, a + b);
			commands += air.commands;
		}
		say("exchange", LOSS[i], &keys);
		say("join", LOSS[i], &join);
		say("total", LOSS[i], &total);
		within(&keys, LOSS[i], &KEYS);
		within(&join, LOSS[i], &JOIN[i]);
		printk("            commands heard, mean x10: %u; %u failed before the slot\n",
		       total.n != 0u ? commands * 10u / total.n : 0u, early);
		zassert_true(total.bad <= early + SEEDS / 20u, "%u joins failed",
			     total.bad - early);
	}
}

ZTEST(eq_lossy, test_a_rear_groups_with_a_front)
{
	static const struct bound KEYS = { 5300, 5600 };
	static const struct bound JOIN[] = { { 150, 150 }, { 450, 1400 }, { 1200, 3400 },
					     { 3200, 5600 } };
	static struct figures keys, join, total;

	for (uint8_t i = 0; i < ARRAY_SIZE(LOSS); i++) {
		keys = join = total = (struct figures){ 0 };
		for (uint32_t s = 0; s < SEEDS; s++) {
			uint8_t sc[32];
			int64_t t0, t1 = 0;

			start(s, LOSS[i], false, RADIANT_ACT_SHIFTING_FRONT);
			who = &REAR;
			window(RADIANT_ACT_WINDOW_APP);
			scalar(sc);
			memset(&gp, 0, sizeof(gp));
			zassert_ok(eq_gpair_start(&gp, now, sc, RADIANT_ACT_STATIONARY, NULL,
						  NULL, NULL));
			t0 = now;
			while (now - t0 < EQ_GPAIR_ACTION_MS + 5000 && eq_gpair_running(&gp)) {
				slot();
				if (t1 == 0 && gp.state == EQ_GPAIR_JOINING) {
					t1 = now;
				}
			}
			if (gp.state != EQ_GPAIR_GROUPED) {
				total.bad++;
				keys.bad++;
				join.bad++;
				eq_gpair_wipe(&gp);
				continue;
			}
			note(&keys, t1 - t0);
			note(&join, now - t1);
			note(&total, now - t0);
			eq_gpair_wipe(&gp);
		}
		say("exchange", LOSS[i], &keys);
		say("join", LOSS[i], &join);
		say("total", LOSS[i], &total);
		within(&keys, LOSS[i], &KEYS);
		within(&join, LOSS[i], &JOIN[i]);
	}
}

/* ── One thing lost ─────────────────────────────────────────────────────── */

#define ANSWERS 5       /* of this lever's join: Request Control, records 0, 1 and 7,
			 * Request Control */

/* A lever about to join in a quiet room; the answers after `hear` of them are lost `lose`
 * times. */
static void joining(int hear, int lose)
{
	start(1u, 0u, false, RADIANT_ACT_SHIFTING_REAR);
	(void)lever_exchange();
	zassert_equal(l.state, RM_JOINING);
	air.hear_tagged = hear;
	air.lose_tagged = lose;
}

/* The answer to each step in turn is lost: once, and it comes again 250 ms later; twice,
 * and the step is repeated. It was 2.6 s then. No command runs twice. */
ZTEST(eq_lossy, test_what_a_lost_answer_costs)
{
	for (int step = 0; step < ANSWERS; step++) {
		for (int lost = 0; lost <= 3; lost++) {
			static const int32_t MOST[] = { 0, 300, 750, 1150 };
			static int64_t none;
			uint32_t ran;
			int64_t ms;

			joining(step, lost);
			ran = comp.core.proc_serial;
			ms = lever_join();
			zassert_equal(l.state, RM_READY);
			zassert_equal(air.lose_tagged, 0);
			none = lost == 0 ? ms : none;
			zassert_true(ms - none <= MOST[lost], "step %d, %d lost: %d ms more",
				     step, lost, (int)(ms - none));
			zassert_equal(comp.core.proc_serial - ran, (uint32_t)ANSWERS,
				      "each command ran once");
			zassert_equal(air.counters, (uint32_t)ANSWERS);
		}
	}
}

/* In a lossy room too: what ran is what had a counter of its own, and the component has
 * the description. */
ZTEST(eq_lossy, test_a_repeat_never_runs_again)
{
	uint32_t again = 0;

	for (uint32_t s = 0; s < SEEDS; s++) {
		const struct radiant_act_slot *sl;
		uint32_t ran;

		start(s, 30u, true, RADIANT_ACT_SHIFTING_REAR);
		(void)lever_exchange();
		ran = comp.core.proc_serial;
		(void)lever_join();
		zassert_equal(comp.core.proc_serial - ran, air.counters);
		again += air.again;
		if (l.state != RM_READY) {
			continue;
		}
		sl = &comp.core.slots[l.p.slot];
		zassert_true(sl->session_active && sl->has_desc_rev);
		zassert_equal(sl->desc_rev, 1);
		zassert_equal(sl->desc[1][2], RADIANT_ACT_SHIFTING_FN_HARDER);
	}
	zassert_true(again > SEEDS, "%u", again);
}

/* The component starts again at every step of the join, its answer lost: the lever takes
 * the new session, and begins again. */
ZTEST(eq_lossy, test_a_component_restart_in_the_join)
{
	for (int step = 0; step < ANSWERS; step++) {
		for (int wait = 0; wait <= 600; wait += 200) {
			uint32_t ran;
			int64_t t0;

			joining(step, 1000);
			while (air.hear_tagged != 0 || air.lose_tagged == 1000) {
				slot();
			}
			for (int64_t end = now + wait; now < end;) {
				slot();
			}
			zassert_equal(l.state, RM_JOINING);
			radiant_act_power_loss(&comp.core, now, 0);
			air.lose_tagged = 0;
			air.failed = false;
			load();
			ran = comp.core.proc_serial;
			air.counters = 0u;
			t0 = now;
			(void)lever_join();
			zassert_equal(l.state, RM_READY, "step %d, %d ms", step, wait);
			zassert_true(now - t0 <= 800, "step %d, %d ms: %d ms", step, wait,
				     (int)(now - t0));
			zassert_equal(l.ctl.session_id, comp.core.session_id);
			zassert_true(comp.core.slots[l.p.slot].session_active);
			zassert_true(comp.core.slots[l.p.slot].has_desc_rev);
			zassert_true(comp.core.proc_serial - ran <= air.counters);
		}
	}
}

/* A step's command cannot be delivered for a time. After more than the component's 1 s it
 * is answered *expired*, which is no refusal: the step goes again, as a new command. */
ZTEST(eq_lossy, test_a_command_that_comes_too_late)
{
	for (int step = 0; step < ANSWERS; step++) {
		for (int deaf = 500; deaf <= 3500; deaf += 1000) {
			int64_t t0;

			joining(step, 0);
			while (air.hear_tagged != 0) {
				slot();
			}
			t0 = now;
			air.deaf_until = now + deaf;
			(void)lever_join();
			zassert_equal(l.state, RM_READY, "step %d, %d ms: state %d", step, deaf,
				      l.state);
			zassert_true(now - t0 <= deaf + 500, "step %d, %d ms: %d ms", step, deaf,
				     (int)(now - t0));
		}
	}
}

/* No answer ever comes: the same command only up to its 2.52 s, then a new one, and the
 * join ends. Not more on the air than one command in 400 ms. */
ZTEST(eq_lossy, test_repeats_end_at_the_age)
{
	uint32_t commands;
	int64_t t0;

	joining(1, 1000000);
	while (air.hear_tagged != 0) {
		slot();
	}
	commands = air.commands;
	t0 = now;
	air.counters = 0u;
	(void)lever_join();
	zassert_equal(l.state, RM_FAILED);
	zassert_true(now - t0 <= RM_JOIN_MS);
	zassert_true(air.max_age > 200u && air.max_age < RADIANT_ACT_MAX_AGE_SO_FAR,
		     "%u0 ms", air.max_age);
	zassert_true(air.counters >= 10u && air.counters <= 12u, "%u", air.counters);
	zassert_true(air.commands - commands <= (uint32_t)(RM_JOIN_MS / 400 + 1), "%u",
		     air.commands - commands);
}

/* A press now: how long until the component has it. */
static int64_t press(uint8_t button)
{
	int64_t t0 = now;

	air.input_t = 0;
	zassert_ok(rm_link_input(&l, now, button, true));
	while (air.input_t == 0 && now - t0 < 1000) {
		slot();
	}
	return now - t0;
}

/* A press the moment the lever is ready does not wait behind a repeat: at most behind the
 * one transfer the radio has already. */
ZTEST(eq_lossy, test_a_press_does_not_wait_behind_a_repeat)
{
	for (uint32_t s = 0; s < SEEDS; s++) {
		int64_t ms;

		start(s, 30u, true, RADIANT_ACT_SHIFTING_REAR);
		(void)lever_exchange();
		(void)lever_join();
		if (l.state != RM_READY) {
			continue;
		}
		zassert_true(l.q_n <= 1u && (l.q_n == 0u || l.busy), "%u wait", l.q_n);
		air.loss = 0u;
		air.scan = false;
		ms = press(0u);
		zassert_true(ms <= 45, "seed %u: %d ms", s, (int)ms);
	}
}

/* The last answer comes when the repeat waits, or is with the radio: the lever is ready
 * with nothing left to send. */
ZTEST(eq_lossy, test_an_answer_ends_the_repeat)
{
	for (int with_radio = 0; with_radio <= 1; with_radio++) {
		uint32_t commands;
		int64_t t0;

		joining(ANSWERS - 1, 1000000);
		while (air.hear_tagged != 0 || air.lose_tagged == 1000000 || l.q_n != 0u) {
			slot();
		}
		air.refuse = with_radio == 0;
		commands = air.commands;
		t0 = now;
		while (l.q_n == 0u) {
			slot();
			zassert_true(now - t0 < 1000, "no repeat");
		}
		zassert_equal(l.busy, with_radio != 0);
		zassert_equal(l.state, RM_JOINING);
		lever_hear(air.answer, 16u);
		zassert_equal(l.state, RM_READY);
		if (with_radio != 0) {
			lever_sent(false);
			air.reply_len = 0u;
		}
		zassert_equal(l.q_n, 0u);
		air.refuse = false;
		for (int i = 0; i < 100; i++) {
			slot();
		}
		zassert_equal(air.commands, commands);
	}
}

/* Paired, and the component started again: Request Control goes in the background, and
 * is not repeated while its answers are lost, so presses go at once. */
ZTEST(eq_lossy, test_no_repeat_beside_presses)
{
	joining(0, 0);
	(void)lever_join();
	zassert_equal(l.state, RM_READY);
	radiant_act_power_loss(&comp.core, now, 0);
	load();
	air.lose_tagged = 1000000;
	while (!l.rejoin) {
		slot();
	}
	air.commands = 0u;
	for (int64_t end = now + 2000; now < end;) {
		slot();
	}
	zassert_equal(air.commands, 1u, "%u", air.commands);
	for (int i = 0; i < 20; i++) {
		uint8_t button = i & 1u;
		int64_t ms = press(button);

		zassert_true(ms <= 45, "press %d: %d ms", i, (int)ms);
		zassert_ok(rm_link_input(&l, now, button, false));
		for (int64_t end = now + 390; now < end;) {
			slot();
		}
	}
}

/* The same for a rear's commands: an answer lost twice is asked for again after 0.5 s, and
 * a command the front's radio did not acknowledge goes again soon, for the step's 4 s. */
ZTEST(eq_lossy, test_what_a_grouping_step_costs)
{
	for (int lost = 0; lost <= 2; lost++) {
		for (int hear = 0; hear < 2; hear++) {
			uint8_t sc[32];
			uint32_t ran = 0;
			int64_t t1 = 0;

			start(1u, 0u, false, RADIANT_ACT_SHIFTING_FRONT);
			who = &REAR;
			window(RADIANT_ACT_WINDOW_APP);
			scalar(sc);
			memset(&gp, 0, sizeof(gp));
			zassert_ok(eq_gpair_start(&gp, now, sc, RADIANT_ACT_STATIONARY, NULL,
						  NULL, NULL));
			air.hear_tagged = hear;
			air.lose_tagged = lost;
			while (eq_gpair_running(&gp)) {
				slot();
				if (t1 == 0 && gp.state == EQ_GPAIR_JOINING) {
					t1 = now;
					ran = comp.core.proc_serial;
				}
			}
			zassert_equal(gp.state, EQ_GPAIR_GROUPED);
			zassert_equal(comp.core.proc_serial - ran, 2u, "each ran once");
			zassert_true(now - t1 <= 150 + (lost == 2 ? 750 : 300 * lost),
				     "%d lost after %d: %d ms", lost, hear, (int)(now - t1));
			eq_gpair_wipe(&gp);
		}
	}
}
