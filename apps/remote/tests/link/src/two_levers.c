/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Two levers (src/rm_link.c, unmodified) on one gear changer (radiant's core and its
 * shifting kind), pressed at the same moment.
 *
 * The gear changer is on the standby grid: slot k begins at k * 8.3313 ms, and in
 * standby only every 30th slot is sent. What goes in slot k + 1 is loaded at slot k. A
 * lever's frame goes in the reply slot of a beacon it hears, if the lever handed it over
 * before that beacon. A tagged answer is a burst: it has no reply slot. When both levers
 * reply to one beacon,
 *   - of equal strength (EQUAL), the gear changer hears neither and acknowledges nothing;
 *   - with capture (CAPTURE), it hears one and acknowledges it, and both levers take that
 *     for their own acknowledgement: it names nobody.
 * `both_ack`: a lever acknowledges the answers to the other lever too, as the radio does
 * today. At equal strength the two acknowledgements then spoil each other, and the gear
 * changer gives the answer up.
 *
 * Every step the gear changer takes is counted against the press it came from, so a
 * press lost and a press run twice are both seen.
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md 13, 14;
 * docs/radiant-shifting.md 3.4, 5.1, 8). No ANT+ document was read for it.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_core.h>
#include <radiant/radiant_act_shifting.h>
#include <radiant/radiant_profile_actuator.h>

#include "rm_link.h"

#define DEVNUM     0x5151u
#define SLOT_NS    8331298LL    /* 273 / 32768 s */
#define HOLD_MS    80
#define RADIO_GIVES_UP_MS 500  /* no beacon for a frame it holds (radiant_ant.c) */
#define LINGER_MS  3000         /* CONFIG_REMOTE_LINGER_MS */
#define PRESSES    400u
/* of each row of test_print_the_numbers; -DLEVER_NUMBERS=400 for a table to quote */
#if !defined(LEVER_NUMBERS)
#define LEVER_NUMBERS 40
#endif

enum air_mode { EQUAL, CAPTURE };

static struct gear {
	struct radiant_act_core core;
	struct radiant_act_shifting gc;
	struct radiant_act_shifting_config sc;
	struct radiant_act_config cfg;
} comp;

/* One lever: a control, its frame at the radio, and its present press. */
static struct lever {
	struct rm_link l;
	uint8_t out[24];
	uint8_t out_n;
	int64_t out_t;
	bool latched;           /* handed over before the beacon under way */
	int64_t linger;
	int64_t press_t;        /* 0: none to come */
	int64_t release_t;
	int64_t pressed_t;
	uint8_t runs;           /* steps the gear changer took for it */
	int64_t ran_t;
	uint32_t tries;         /* page 35 frames on the air */
	int64_t try_t[8];
	uint32_t inputs_ok;     /* ... acknowledged */
	bool wins;              /* CAPTURE: it is the stronger one now */
	bool gone;              /* its battery is out */
	bool after_end;         /* counted(): its *released* ran as another tap */
} lev[2];

static struct {
	uint32_t k;
	uint32_t busy;
	bool failed;
	enum air_mode mode;
	bool both_ack;
	uint8_t loss;           /* %, of every frame each way */
	uint32_t clashes;
	uint32_t drop_acks;     /* frames that arrive and are not acknowledged */
	uint32_t lose_answers;
	struct radiant_act_tx tx;
} air;

static int64_t now;
static uint32_t rng;
static uint32_t dice;
static struct radiant_act_kind_ops ops;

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

/* ── The gear changer ───────────────────────────────────────────────────── */

/* The kind's own action, counted by the slot that asked for it. */
static bool counted(struct radiant_act_core *c, struct radiant_act_proc *p, uint8_t action,
		    int32_t value)
{
	for (size_t i = 0; i < ARRAY_SIZE(lev); i++) {
		if (lev[i].l.ctl_ready && lev[i].l.ctl.slot == p->slot && !p->internal) {
			/* A press whose *held* were all lost has ended at the gear changer
			 * after 300 ms. Its *released* then has the 2 bits of the newest
			 * press id and no press to end, and 14.4 takes it for the press 4
			 * ahead. That is the gear changer's rule, not the lever's. */
			if (lev[i].runs != 0u && p->f.p[3] == RADIANT_ACT_ACTION_RELEASED) {
				lev[i].after_end = true;
				continue;
			}
			if (lev[i].runs++ == 0u) {
				lev[i].ran_t = now;
			}
		}
	}
	return radiant_act_shifting_ops.action(c, p, action, value);
}

static void load(void)
{
	radiant_act_advance(&comp.core, now);
	radiant_act_radiant_slot(&comp.core, now, &air.tx);
}

static void gear_start(void)
{
	static const struct radiant_act_io io = { .random = rnd };

	ops = radiant_act_shifting_ops;
	ops.action = counted;
	memset(&comp, 0, sizeof(comp));
	radiant_act_shifting_config_defaults(&comp.sc);
	comp.sc.gear_count = 12;
	comp.sc.gear = 6;
	zassert_ok(radiant_act_shifting_init(&comp.gc, &comp.sc));
	radiant_act_config_defaults(&comp.cfg, RADIANT_ACT_KIND_GEAR_CHANGER);
	radiant_act_shifting_configure(&comp.sc, &comp.cfg);
	comp.cfg.devnum = DEVNUM;
	comp.cfg.has_radiant = true;
	comp.cfg.table_size = RADIANT_ACT_SLOTS;
	zassert_ok(radiant_act_core_init(&comp.core, &comp.cfg, &ops, &comp.gc, &io, now));
	radiant_act_shifting_start(&comp.core);
	air.busy = 0u;
	air.failed = false;
	load();
}

/* It lost power: a new session, the slots from its records. */
static void gear_restart(void)
{
	static struct radiant_act_slot was[RADIANT_ACT_SLOTS];
	uint32_t session = comp.core.session_id;

	memcpy(was, comp.core.slots, sizeof(was));
	gear_start();
	zassert_not_equal(comp.core.session_id, session);
	for (size_t i = 0; i < ARRAY_SIZE(was); i++) {
		struct radiant_act_slot *s = &comp.core.slots[i];

		if (!was[i].used) {
			continue;
		}
		s->used = true;
		s->index = (uint8_t)i;
		s->role = was[i].role;
		s->transport = was[i].transport;
		s->has_key = true;
		memcpy(s->k_slot, was[i].k_slot, sizeof(s->k_slot));
		s->key_id = was[i].key_id;
		memcpy(s->desc, was[i].desc, sizeof(s->desc));
		s->desc_have = was[i].desc_have;
		s->has_desc_rev = was[i].has_desc_rev;
		s->desc_rev = was[i].desc_rev;
		zassert_ok(radiant_act_k_sess(s->k_slot, comp.core.session_id, DEVNUM,
					      &s->k_sess));
	}
}

static void sleep_now(void)
{
	comp.core.awake_until = now;
}

/* ── The levers ─────────────────────────────────────────────────────────── */

static int lever_send(struct lever *v, const uint8_t *data, uint8_t n)
{
	if (v->out_n != 0u) {
		return -EBUSY;
	}
	memcpy(v->out, data, n);
	v->out_n = n;
	v->out_t = now;
	return 0;
}

static int send_frame(void *user, const uint8_t frame[8])
{
	return lever_send(user, frame, 8u);
}

static int send_burst(void *user, const uint8_t burst[24])
{
	return lever_send(user, burst, 24u);
}

static void sent(struct lever *v, bool ok)
{
	v->inputs_ok += ok && v->out[0] == RADIANT_ACT_PAGE_INPUT ? 1u : 0u;
	v->out_n = 0u;
	v->latched = false;
	rm_link_sent(&v->l, now, ok);
}

static bool listens(const struct lever *v)
{
	return !v->gone && (rm_link_busy(&v->l) || now < v->linger);
}

static void buttons(struct lever *v, int64_t upto)
{
	if (v->press_t != 0 && v->press_t <= upto) {
		now = v->press_t;
		v->press_t = 0;
		v->pressed_t = now;
		v->linger = now + LINGER_MS;
		(void)rm_link_input(&v->l, now, 0u, true);
	}
	if (v->press_t == 0 && v->release_t != 0 && v->release_t <= upto) {
		now = v->release_t;
		v->release_t = 0;
		(void)rm_link_input(&v->l, now, 0u, false);
	}
}

/* ── The air ────────────────────────────────────────────────────────────── */

static int64_t t_of(uint32_t k)
{
	return 1000 + (int64_t)k * SLOT_NS / 1000000;
}

static void arrive(struct lever *v)
{
	(void)radiant_act_radiant_receive(&comp.core, now, v->out, v->out_n);
}

static void replies(int64_t t, const bool heard[2])
{
	struct lever *r[2];
	size_t n = 0;

	for (size_t i = 0; i < 2u; i++) {
		if (heard[i] && lev[i].latched) {
			r[n++] = &lev[i];
			if (lev[i].out[0] == RADIANT_ACT_PAGE_INPUT) {
				if (lev[i].tries < ARRAY_SIZE(lev[i].try_t)) {
					lev[i].try_t[lev[i].tries] = t;
				}
				lev[i].tries++;
			}
		}
	}
	now = t + 3;
	if (n == 1u) {
		bool there = arrives();
		bool ok = there && arrives();

		if (there) {
			arrive(r[0]);
		}
		if (there && air.drop_acks != 0u) {
			air.drop_acks--;
			ok = false;
		}
		air.busy = r[0]->out_n == 24u ? 1u : 0u;
		sent(r[0], ok);
	} else if (n == 2u) {
		size_t w = r[0]->wins ? 0u : 1u;

		air.clashes++;
		if (air.mode == EQUAL) {
			sent(r[0], false);
			sent(r[1], false);
			return;
		}
		arrive(r[w]);
		air.busy = r[w]->out_n == 24u ? 1u : 0u;
		sent(r[w], true);
		sent(r[1u - w], r[1u - w]->out_n == 8u); /* a burst breaks off */
	}
}

static void tagged(int64_t t)
{
	uint8_t buf[16];
	bool there[2];
	bool ok = false;

	memcpy(buf, air.tx.packets[0], 8);
	memcpy(&buf[8], air.tx.packets[1], 8);
	for (size_t i = 0; i < 2u; i++) {
		there[i] = listens(&lev[i]) && arrives();
		ok = ok || (there[i] && (air.both_ack || lev[i].l.ctl.slot == air.tx.tagged_to));
	}
	if (there[0] && there[1] && air.both_ack && air.mode == EQUAL) {
		ok = false;     /* two acknowledgements at once */
	}
	if (air.lose_answers != 0u) {
		air.lose_answers--;
		ok = false;
	}
	if (!ok) {
		air.busy = 1u;
		air.failed = true;
		return;
	}
	load();
	now = t + 7;
	for (size_t i = 0; i < 2u; i++) {
		if (there[i]) {
			rm_link_hear(&lev[i].l, now, DEVNUM, buf, 16u);
		}
	}
}

static void slot(void)
{
	int64_t t = t_of(++air.k);

	for (size_t i = 0; i < 2u; i++) {
		buttons(&lev[i], t);
		if (lev[i].out_n != 0u && t - lev[i].out_t >= RADIO_GIVES_UP_MS) {
			now = t;
			sent(&lev[i], false);
		}
		lev[i].latched = lev[i].out_n != 0u;
	}
	now = t;
	if (air.busy != 0u) {
		if (--air.busy == 0u && air.failed) {
			air.failed = false;
			(void)radiant_act_tagged_failed(&comp.core, &air.tx);
		}
		load();
	} else if (air.tx.npackets == 2u) {
		tagged(t);
	} else {
		bool heard[2];
		bool sends = air.tx.npackets != 0u;
		uint8_t buf[8];

		for (size_t i = 0; i < 2u; i++) {
			heard[i] = sends && listens(&lev[i]) && arrives();
		}
		memcpy(buf, air.tx.packets[0], 8);
		load();                 /* slot k + 1, before the reply to k */
		now = t + 1;
		for (size_t i = 0; i < 2u; i++) {
			if (heard[i]) {
				rm_link_hear(&lev[i].l, now, DEVNUM, buf, 8u);
			}
		}
		replies(t, heard);      /* its event comes after the message's */
	}
	for (size_t i = 0; i < 2u; i++) {
		rm_link_tick(&lev[i].l, now);
	}
}

static void run_ms(int64_t ms)
{
	for (int64_t end = now + ms; now < end;) {
		slot();
	}
}

/* ── Pairing, and one state every case starts from ──────────────────────── */

static void pair(struct lever *v, uint8_t at, uint8_t function)
{
	static struct rm_control controls[2];
	struct rm_control *c = &controls[v - lev];
	const struct rm_io io = {
		.user = v, .send_frame = send_frame, .send_burst = send_burst,
	};
	bool filled[RADIANT_ACT_SLOTS] = { false };
	uint8_t scalar[32];

	c->id = 0u;
	c->function = function;
	for (uint8_t i = 0; i < 32u; i++) {
		scalar[i] = (uint8_t)rnd(NULL, 8);
	}
	for (uint8_t i = 0; i < at; i++) {
		filled[i] = !comp.core.slots[i].used;
		comp.core.slots[i].used = true;
	}
	zassert_ok(radiant_act_open_window(&comp.core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	rm_link_init(&v->l, &io, c, 1u, 1u, 0xC0FFEE01u + at, NULL);
	zassert_ok(rm_link_pair(&v->l, now, RADIANT_ACT_WINDOW_REMOTE, 0u, scalar,
				comp.core.device_type, RADIANT_ACT_PERIOD_STANDBY));
	zassert_true(rm_link_candidate(&v->l, now, DEVNUM));
	for (int i = 0; i < 4000 && v->l.state != RM_READY && v->l.state != RM_FAILED; i++) {
		slot();
	}
	zassert_equal(v->l.state, RM_READY, "state %d", v->l.state);
	zassert_equal(v->l.ctl.slot, at);
	for (uint8_t i = 0; i < at; i++) {
		if (filled[i]) {
			comp.core.slots[i].used = false;
		}
	}
	run_ms(6000);
}

static void both(uint8_t slot_a, uint8_t slot_b)
{
	memset(&air, 0, sizeof(air));
	memset(lev, 0, sizeof(lev));
	rng = 0x13579BDFu;
	dice = 0x2468ACE1u;
	now = 1000;
	gear_start();
	lev[1].gone = true;
	pair(&lev[0], slot_a, RADIANT_ACT_SHIFTING_FN_HARDER);
	lev[0].gone = true;
	lev[1].gone = false;
	pair(&lev[1], slot_b, RADIANT_ACT_SHIFTING_FN_EASIER);
	lev[0].gone = false;
}

static uint32_t shown(const struct lever *v)
{
	return v->l.n.unconfirmed + v->l.n.given_up;
}

static void ready(struct lever *v)
{
	v->runs = 0u;
	v->tries = 0u;
	v->inputs_ok = 0u;
	v->after_end = false;
}

/* Both pressed, `gap` ms apart, from the next slot on, and all of it over. */
static void press_both(int64_t in, int64_t gap)
{
	for (size_t i = 0; i < 2u; i++) {
		ready(&lev[i]);
		lev[i].press_t = now + in + (i == 0u ? 0 : gap);
		lev[i].release_t = lev[i].press_t + HOLD_MS;
	}
	run_ms(2600);
}

static void accounted(void)
{
	for (size_t i = 0; i < 2u; i++) {
		const struct rm_counts *n = &lev[i].l.n;

		zassert_equal(n->presses, n->confirmed + n->unconfirmed + n->given_up,
			      "%zu: %u pressed, %u + %u + %u", i, n->presses, n->confirmed,
			      n->unconfirmed, n->given_up);
		zassert_equal(lev[i].l.await_n, 0u);
	}
}

struct tally {
	uint32_t presses;
	uint32_t ran;
	uint32_t twice;
	uint32_t given_up;
	uint32_t unconfirmed;
	uint32_t expired;       /* the count the code had before, any of them */
	uint32_t silent;        /* did not run, and was not shown */
	uint32_t wrong;         /* ran, and was shown as failed */
	uint32_t ms_n;
	uint16_t ms[4u * PRESSES];
};

static int by_ms(const void *a, const void *b)
{
	return (int)*(const uint16_t *)a - (int)*(const uint16_t *)b;
}

static uint32_t pct(struct tally *t, uint32_t p)
{
	return t->ms_n == 0u ? 0u : t->ms[(t->ms_n - 1u) * p / 100u];
}

static void print_tally(const char *what, struct tally *t)
{
	qsort(t->ms, t->ms_n, sizeof(t->ms[0]), by_ms);
	printk("  %-34s presses %4u ran %4u twice %u expired %3u given up %3u unconfirmed %3u "
	       "silent %3u wrong %3u; ms P50 %3u P95 %3u max %4u\n",
	       what, t->presses, t->ran, t->twice, t->expired, t->given_up, t->unconfirmed,
	       t->silent, t->wrong, pct(t, 50), pct(t, 95), pct(t, 100));
}

/* `pairs` presses 0-10 ms apart, at any phase of the beacon. `lone`: lever 0 only. */
static void tally(struct tally *t, uint32_t pairs, bool standby, bool lone)
{
	memset(t, 0, sizeof(*t));
	for (uint32_t n = 0; n < pairs; n++) {
		uint32_t failed[2];
		uint32_t expired[2];
		struct rm_counts was[2];

		for (size_t i = 0; i < 2u; i++) {
			was[i] = lev[i].l.n;
			failed[i] = shown(&lev[i]);
			expired[i] = lev[i].l.n.expired;
			lev[i].wins = false;
		}
		lev[step(&dice) & 1u].wins = true;
		if (standby) {
			sleep_now();
			run_ms(1000);
		}
		if (lone) {
			ready(&lev[0]);
			ready(&lev[1]);
			lev[0].press_t = now + 1 + step(&dice) % 250u;
			lev[0].release_t = lev[0].press_t + HOLD_MS;
			run_ms(2600);
		} else {
			press_both(1 + step(&dice) % 250u, step(&dice) % 11u);
		}
		for (size_t i = 0; i < (lone ? 1u : 2u); i++) {
			const struct lever *v = &lev[i];

			t->presses++;
			t->given_up += v->l.n.given_up - was[i].given_up;
			t->unconfirmed += v->l.n.unconfirmed - was[i].unconfirmed;
			t->expired += v->l.n.expired != expired[i] ? 1u : 0u;
			if (v->runs == 0u) {
				t->silent += shown(v) == failed[i] ? 1u : 0u;
			} else {
				t->ran++;
				t->twice += v->runs > 1u ? 1u : 0u;
				t->wrong += shown(v) != failed[i] ? 1u : 0u;
				if (t->ms_n < ARRAY_SIZE(t->ms)) {
					t->ms[t->ms_n++] = (uint16_t)(v->ran_t - v->pressed_t);
				}
			}
		}
		run_ms(1200);
	}
}

static struct tally tl;

ZTEST_SUITE(rm_levers, NULL, NULL, NULL, NULL, NULL);

/* The first fault: at equal strength the two frames spoil each other. One beacon later
 * both went again, and so on until both presses had expired. */
ZTEST(rm_levers, test_equal_awake)
{
	both(0u, 1u);
	air.mode = EQUAL;
	tally(&tl, PRESSES, false, false);
	print_tally("equal, awake, slots 0 1", &tl);
	accounted();
	zassert_true(air.clashes >= PRESSES / 4u, "%u beacons with two replies", air.clashes);
	zassert_equal(tl.ran, tl.presses);
	zassert_equal(tl.twice, 0u);
	zassert_equal(tl.given_up + tl.unconfirmed, 0u);
	zassert_true(pct(&tl, 100) < 60u, "%u ms", pct(&tl, 100));
}

/* The same out of standby, a beacon every 250 ms, for every two slots next to each
 * other. The press still goes inside its second. */
ZTEST(rm_levers, test_equal_standby)
{
	for (uint8_t a = 0; a < 6u; a++) {
		char what[40];

		both(a, a + 1u);
		air.mode = EQUAL;
		tally(&tl, 100u, true, false);
		snprintk(what, sizeof(what), "equal, standby, slots %u %u", a, a + 1u);
		print_tally(what, &tl);
		accounted();
		zassert_true(air.clashes >= 80u, "%u", air.clashes);
		zassert_equal(tl.ran, tl.presses);
		zassert_equal(tl.twice, 0u);
		zassert_equal(tl.given_up + tl.unconfirmed, 0u);
		zassert_true(pct(&tl, 100) <= 1000u, "%u ms", pct(&tl, 100));
	}
}

/* Capture: one runs, and both saw the acknowledgement. When the *released* of the other
 * arrives, that makes the tap (shifting 3.4 rule 5). When it is captured too, the press is
 * lost and shown. Nothing runs twice, and nothing is lost in silence. */
ZTEST(rm_levers, test_capture)
{
	for (int standby = 0; standby < 2; standby++) {
		both(0u, 1u);
		air.mode = CAPTURE;
		tally(&tl, PRESSES, standby != 0, false);
		print_tally(standby != 0 ? "capture, standby" : "capture, awake", &tl);
		accounted();
		zassert_true(air.clashes >= PRESSES / 4u);
		zassert_equal(tl.twice, 0u);
		zassert_equal(tl.silent, 0u);
		zassert_equal(tl.wrong, 0u);
		zassert_equal(tl.ran + tl.unconfirmed, tl.presses);
	}
}

/* The second fault: a press whose acknowledgement was the other lever's, and its
 * *released* as well. An answer to a later press must not hide that. */
static void hidden_loss(bool standby)
{
	struct lever *v = &lev[1];
	uint32_t frames;

	both(0u, 1u);
	air.mode = CAPTURE;
	lev[0].wins = true;
	if (standby) {
		sleep_now();
		run_ms(1000);
	}
	ready(&lev[0]);
	ready(v);
	/* both frames wait for the same beacon, twice */
	(void)rm_link_input(&lev[0].l, now, 0u, true);
	(void)rm_link_input(&v->l, now, 0u, true);
	while (v->inputs_ok == 0u) {
		slot();
	}
	zassert_equal(air.clashes, 1u);
	run_ms(30);
	(void)rm_link_input(&lev[0].l, now, 0u, false);
	(void)rm_link_input(&v->l, now, 0u, false);
	while (v->inputs_ok == 1u) {
		slot();
	}
	zassert_equal(air.clashes, 2u);
	zassert_equal(v->runs, 0u, "neither was heard");
	zassert_equal(lev[0].runs, 1u);
	zassert_false(rm_link_take_failed(&v->l), "not yet");
	/* the lever's next press is answered at once */
	ready(v);
	v->press_t = now + 100;
	v->release_t = now + 180;
	run_ms(300);
	zassert_equal(v->runs, 1u, "the second press alone");
	frames = v->tries;
	zassert_true(rm_link_busy(&v->l), "the channel stays open for the answer");
	run_ms(400);
	zassert_equal(v->l.n.unconfirmed, 1u);
	zassert_equal(v->l.n.confirmed, 1u);
	zassert_true(rm_link_take_failed(&v->l), "the rider is told");
	zassert_false(rm_link_take_failed(&v->l), "once");
	run_ms(4000);
	zassert_equal(v->tries, frames, "nothing is sent again");
	zassert_equal(v->runs, 1u);
	zassert_false(rm_link_busy(&v->l));
	zassert_equal(lev[0].l.n.unconfirmed, 0u);
	accounted();
}

ZTEST(rm_levers, test_a_captured_press_is_shown_awake)
{
	hidden_loss(false);
}

ZTEST(rm_levers, test_a_captured_press_is_shown_from_standby)
{
	hidden_loss(true);
}

/* The gear changer restarts while one lever's input waits for its beacon and the other's
 * for its answer. Neither runs in the new session, both are shown, once, and both levers
 * work again. */
ZTEST(rm_levers, test_restart_with_presses_under_way)
{
	for (int standby = 0; standby < 2; standby++) {
		both(1u, 2u);
		air.mode = EQUAL;
		if (standby != 0) {
			sleep_now();
			run_ms(1000);
		}
		ready(&lev[0]);
		ready(&lev[1]);
		(void)rm_link_input(&lev[0].l, now, 0u, true);
		(void)rm_link_input(&lev[1].l, now, 0u, true);
		while (lev[1].tries == 0u) {
			slot();
		}
		zassert_equal(air.clashes, 1u);
		zassert_true(lev[0].l.q[lev[0].l.q_head].waiting);
		gear_restart();
		/* The Request Control that takes each lever back into the new session does not
		 * wait like an input: at equal strength the two would spoil each other on every
		 * beacon. */
		air.mode = CAPTURE;
		lev[0].wins = true;
		if (standby != 0) {
			sleep_now();
		}
		run_ms(60);
		(void)rm_link_input(&lev[0].l, now, 0u, false);
		(void)rm_link_input(&lev[1].l, now, 0u, false);
		run_ms(8000);
		for (size_t i = 0; i < 2u; i++) {
			zassert_equal(lev[i].runs, 0u, "%zu: of the old session", i);
			zassert_equal(shown(&lev[i]), 1u, "%zu: %u", i, shown(&lev[i]));
			zassert_true(rm_link_take_failed(&lev[i].l));
			zassert_equal(lev[i].l.ctl.session_id, comp.core.session_id);
		}
		accounted();
		air.mode = EQUAL;
		press_both(1, 5);
		zassert_equal(lev[0].runs, 1u);
		zassert_equal(lev[1].runs, 1u);
		accounted();
	}
}

/* Out of standby a press waits half a second for its beacon, and the rider presses again
 * meanwhile. The second press stays behind the first (its counter is higher: after it the
 * gear changer would refuse the first), and both run, once. */
ZTEST(rm_levers, test_a_second_press_behind_a_waiting_one)
{
	struct lever *v = &lev[1];
	uint8_t gear;

	both(1u, 2u);
	air.mode = EQUAL;
	sleep_now();
	run_ms(1000);
	ready(&lev[0]);
	ready(v);
	gear = comp.gc.gear;
	(void)rm_link_input(&lev[0].l, now, 0u, true);
	v->press_t = now;
	v->release_t = now + 80;
	while (v->tries == 0u) {
		slot();
	}
	zassert_equal(air.clashes, 1u);
	run_ms(100);
	(void)rm_link_input(&lev[0].l, now, 0u, false);
	zassert_true(v->l.q[v->l.q_head].waiting);
	v->press_t = now + 20;
	v->release_t = now + 100;
	run_ms(3000);
	zassert_equal(lev[0].runs, 1u);
	zassert_equal(v->runs, 2u, "%u", v->runs);
	zassert_equal(comp.gc.gear, gear + 1u - 2u);
	zassert_equal(v->l.n.confirmed, 2u);
	zassert_equal(shown(v), 0u);
	accounted();
}

/* Hold to repeat, with a tenth of the frames lost each way. The keep-alives of a lever in
 * a high slot wait as well: they still come in time, and a hold still makes its three
 * shifts and no more. */
ZTEST(rm_levers, test_a_hold_repeats_as_before)
{
	both(3u, 5u);
	air.loss = 10u;
	for (uint32_t n = 0; n < 40u; n++) {
		struct lever *v = &lev[n & 1u];
		uint8_t gear = comp.gc.gear;

		ready(v);
		v->press_t = now + 1 + n % 8u;
		v->release_t = v->press_t + 1800;
		run_ms(4000);
		zassert_equal(comp.gc.gear, (n & 1u) == 0u ? gear + 3u : gear - 3u,
			      "hold %u: from %u to %u", n, gear, comp.gc.gear);
	}
	accounted();
}

/* The gear changer goes out of range while a press waits: the press ends inside its
 * second, is shown, and does not run when the gear changer is back. */
ZTEST(rm_levers, test_out_of_range_while_it_waits)
{
	struct lever *v = &lev[1];

	both(0u, 5u);
	air.loss = 0u;
	ready(v);
	air.mode = EQUAL;
	(void)rm_link_input(&lev[0].l, now, 0u, true);
	(void)rm_link_input(&v->l, now, 0u, true);
	while (v->tries == 0u) {
		slot();
	}
	zassert_true(v->l.q[v->l.q_head].waiting);
	air.loss = 100u;
	run_ms(100);
	(void)rm_link_input(&lev[0].l, now, 0u, false);
	(void)rm_link_input(&v->l, now, 0u, false);
	run_ms(2000);
	zassert_equal(v->l.n.given_up, 1u);
	zassert_true(rm_link_take_failed(&v->l));
	zassert_false(rm_link_busy(&v->l));
	air.loss = 0u;
	run_ms(1000);
	zassert_equal(v->runs, 0u);
	ready(v);
	v->press_t = now + 1;
	v->release_t = now + 81;
	run_ms(1500);
	zassert_equal(v->runs, 1u);
	zassert_equal(v->l.n.confirmed, 1u);
	accounted();
}

/* A frame that got through and was not acknowledged: the lever in slot 1 lets a beacon
 * pass, hears its answer meanwhile, and has nothing left to send again. */
ZTEST(rm_levers, test_answered_while_it_waits)
{
	both(0u, 3u);
	ready(&lev[1]);
	air.drop_acks = 1u;
	lev[1].press_t = now + 1;
	run_ms(70);
	zassert_equal(lev[1].tries, 1u, "%u", lev[1].tries);
	zassert_equal(lev[1].runs, 1u);
	zassert_equal(lev[1].l.n.confirmed, 1u);
	(void)rm_link_input(&lev[1].l, now, 0u, false);
	run_ms(1000);
	zassert_equal(lev[1].runs, 1u);
	zassert_equal(shown(&lev[1]), 0u);
	accounted();
}

/* One lever alone. In slot 0 every try goes one beacon after the last, as before. In slot
 * n it lets n beacons pass first, and the first try goes at once in any slot. */
ZTEST(rm_levers, test_a_lone_lever)
{
	for (uint8_t at = 0; at < 4u; at++) {
		struct lever *v = &lev[0];
		int64_t t0;

		both(at, 5u);
		ready(v);
		t0 = now;
		v->press_t = now + 1;
		air.loss = 100u;        /* the reply, not the beacon: below */
		(void)rm_link_input(&v->l, now, 0u, true);
		v->press_t = 0;
		for (int i = 0; i < 60 && v->tries < 4u; i++) {
			bool heard[2] = { true, false };
			uint8_t page[8];
			int64_t t = t_of(++air.k);

			now = t;
			v->latched = v->out_n != 0u;
			load();
			memcpy(page, comp.core.held_frame, 8);
			page[0] = RADIANT_ACT_PAGE_STATE;
			now = t + 1;
			rm_link_hear(&v->l, now, DEVNUM, page, 8u);
			replies(t, heard);
			rm_link_tick(&v->l, now);
		}
		zassert_true(v->try_t[0] - t0 <= 9, "slot %u: the first at once", at);
		for (int i = 1; i < 4; i++) {
			zassert_within(v->try_t[i] - v->try_t[i - 1], (at + 1) * 25 / 3, 1,
				       "slot %u: try %d after %d ms", at, i,
				       (int)(v->try_t[i] - v->try_t[i - 1]));
		}
	}
}

/* Everything at once: losses, capture and equal strength in turn, holds, restarts, a
 * lever that forgets. No press runs twice, none is lost in silence, and every one ends in
 * exactly one of the three counts. */
ZTEST(rm_levers, test_no_press_is_lost_in_silence)
{
	uint32_t silent = 0u;
	uint32_t twice = 0u;
	uint32_t told = 0u;
	uint32_t ran = 0u;
	uint32_t again = 0u;

	for (uint32_t seed = 0; seed < 40u; seed++) {
		uint8_t a = (uint8_t)(seed % 3u);

		both(a, (uint8_t)(a + 1u + seed % 2u));
		dice += seed * 0x9E3779B1u;
		for (uint32_t n = 0; n < 40u; n++) {
			uint32_t was[2] = { shown(&lev[0]), shown(&lev[1]) };
			uint32_t d = step(&dice);

			air.loss = (uint8_t)((d >> 8) % 60u);
			air.mode = (d & 1u) != 0u ? EQUAL : CAPTURE;
			air.both_ack = (d & 2u) != 0u;
			lev[0].wins = (d & 4u) != 0u;
			lev[1].wins = !lev[0].wins;
			if ((d & 0x18u) == 0u) {
				sleep_now();
			}
			for (size_t i = 0; i < 2u; i++) {
				ready(&lev[i]);
				lev[i].press_t = now + 1 + (i == 0u ? 0 : (d >> 16) % 30u);
				lev[i].release_t = lev[i].press_t + 20 + (d >> 20) % 400u;
			}
			if ((d & 0xE0u) == 0u) {
				run_ms((d >> 12) % 500u);
				gear_restart();
			}
			run_ms(5000);
			for (size_t i = 0; i < 2u; i++) {
				zassert_equal(lev[i].press_t, 0);
				twice += lev[i].runs > 1u ? 1u : 0u;
				ran += lev[i].runs != 0u ? 1u : 0u;
				again += lev[i].after_end ? 1u : 0u;
				told += shown(&lev[i]) != was[i] ? 1u : 0u;
				silent += lev[i].runs == 0u && shown(&lev[i]) == was[i];
			}
			accounted();
		}
		/* the last press goes with its pairing */
		ready(&lev[0]);
		ready(&lev[1]);
		(void)rm_link_input(&lev[0].l, now, 0u, true);
		(void)rm_link_input(&lev[1].l, now, 0u, true);
		run_ms(seed % 20u);
		rm_link_leave(&lev[0].l, now);
		rm_link_forget(&lev[1].l);
		accounted();
		zassert_false(rm_link_busy(&lev[1].l));
		run_ms(4000);
		zassert_false(rm_link_busy(&lev[0].l));
		accounted();
	}
	printk("  3200 presses: %u ran, %u shown, %u twice, %u in silence; %u ran again on a late "
	       "*released*\n", ran, told, twice, silent, again);
	zassert_equal(twice, 0u);
	zassert_equal(silent, 0u);
}

/* The numbers, with frames lost at random as well (each way). Nothing is asserted: the
 * same rows are printed for the code before. */
ZTEST(rm_levers, test_print_the_numbers)
{
	static const struct {
		const char *what;
		enum air_mode mode;
		bool both_ack;
		uint8_t loss;
		bool standby;
		bool lone;
		uint8_t a;
		uint8_t b;
	} rows[] = {
		{ "lone, awake, slot 0, 0 %", EQUAL, false, 0, false, true, 0, 1 },
		{ "lone, awake, slot 0, 10 %", EQUAL, false, 10, false, true, 0, 1 },
		{ "lone, awake, slot 0, 20 %", EQUAL, false, 20, false, true, 0, 1 },
		{ "lone, awake, slot 1, 10 %", EQUAL, false, 10, false, true, 1, 2 },
		{ "lone, awake, slot 1, 20 %", EQUAL, false, 20, false, true, 1, 2 },
		{ "lone, awake, slot 2, 10 %", EQUAL, false, 10, false, true, 2, 3 },
		{ "lone, awake, slot 2, 20 %", EQUAL, false, 20, false, true, 2, 3 },
		{ "lone, awake, slot 3, 10 %", EQUAL, false, 10, false, true, 3, 0 },
		{ "lone, awake, slot 3, 20 %", EQUAL, false, 20, false, true, 3, 0 },
		{ "lone, standby, slot 0, 0 %", EQUAL, false, 0, true, true, 0, 1 },
		{ "lone, standby, slot 0, 10 %", EQUAL, false, 10, true, true, 0, 1 },
		{ "lone, standby, slot 0, 20 %", EQUAL, false, 20, true, true, 0, 1 },
		{ "lone, standby, slot 1, 10 %", EQUAL, false, 10, true, true, 1, 2 },
		{ "lone, standby, slot 1, 20 %", EQUAL, false, 20, true, true, 1, 2 },
		{ "lone, standby, slot 2, 10 %", EQUAL, false, 10, true, true, 2, 3 },
		{ "lone, standby, slot 2, 20 %", EQUAL, false, 20, true, true, 2, 3 },
		{ "lone, standby, slot 3, 10 %", EQUAL, false, 10, true, true, 3, 0 },
		{ "lone, standby, slot 3, 20 %", EQUAL, false, 20, true, true, 3, 0 },
		{ "equal, awake, slots 0 1, 0 %", EQUAL, false, 0, false, false, 0, 1 },
		{ "equal, awake, slots 0 1, 10 %", EQUAL, false, 10, false, false, 0, 1 },
		{ "equal, awake, slots 0 1, 20 %", EQUAL, false, 20, false, false, 0, 1 },
		{ "equal, awake, slots 1 2, 0 %", EQUAL, false, 0, false, false, 1, 2 },
		{ "equal, awake, slots 1 2, 10 %", EQUAL, false, 10, false, false, 1, 2 },
		{ "equal, awake, slots 1 2, 20 %", EQUAL, false, 20, false, false, 1, 2 },
		{ "equal, awake, slots 2 3, 0 %", EQUAL, false, 0, false, false, 2, 3 },
		{ "equal, awake, slots 2 3, 10 %", EQUAL, false, 10, false, false, 2, 3 },
		{ "equal, awake, slots 2 3, 20 %", EQUAL, false, 20, false, false, 2, 3 },
		{ "equal, standby, slots 0 1, 0 %", EQUAL, false, 0, true, false, 0, 1 },
		{ "equal, standby, slots 0 1, 10 %", EQUAL, false, 10, true, false, 0, 1 },
		{ "equal, standby, slots 0 1, 20 %", EQUAL, false, 20, true, false, 0, 1 },
		{ "equal, standby, slots 1 2, 0 %", EQUAL, false, 0, true, false, 1, 2 },
		{ "equal, standby, slots 1 2, 10 %", EQUAL, false, 10, true, false, 1, 2 },
		{ "equal, standby, slots 1 2, 20 %", EQUAL, false, 20, true, false, 1, 2 },
		{ "equal, standby, slots 2 3, 0 %", EQUAL, false, 0, true, false, 2, 3 },
		{ "equal, standby, slots 2 3, 10 %", EQUAL, false, 10, true, false, 2, 3 },
		{ "equal, standby, slots 2 3, 20 %", EQUAL, false, 20, true, false, 2, 3 },
		{ "equal, standby, slots 1 3, 0 %", EQUAL, false, 0, true, false, 1, 3 },
		{ "capture, awake, slots 0 1, 0 %", CAPTURE, false, 0, false, false, 0, 1 },
		{ "capture, awake, slots 0 1, 10 %", CAPTURE, false, 10, false, false, 0, 1 },
		{ "capture, awake, slots 0 1, 20 %", CAPTURE, false, 20, false, false, 0, 1 },
		{ "capture, standby, slots 0 1, 0 %", CAPTURE, false, 0, true, false, 0, 1 },
		{ "capture, standby, slots 0 1, 10 %", CAPTURE, false, 10, true, false, 0, 1 },
		{ "capture, standby, slots 0 1, 20 %", CAPTURE, false, 20, true, false, 0, 1 },
		{ "equal, awake, both acknowledge", EQUAL, true, 0, false, false, 0, 1 },
		{ "capture, awake, both acknowledge", CAPTURE, true, 0, false, false, 0, 1 },
	};

	for (size_t i = 0; i < ARRAY_SIZE(rows); i++) {
		both(rows[i].a, rows[i].b);
		air.mode = rows[i].mode;
		air.both_ack = rows[i].both_ack;
		air.loss = rows[i].loss;
		tally(&tl, LEVER_NUMBERS, rows[i].standby, rows[i].lone);
		print_tally(rows[i].what, &tl);
	}
}
