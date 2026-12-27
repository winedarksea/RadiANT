/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Two levers, and up to four (src/rm_link.c, unmodified), on one gear changer (radiant's core and its
 * shifting kind), pressed at the same moment.
 *
 * The gear changer is on the standby grid: slot k begins at k * 8.3313 ms, and in
 * standby only every 30th slot is sent. What goes in slot k + 1 is loaded at slot k. A
 * lever's frame goes in the reply slot of a beacon it hears, if the lever handed it over
 * before that beacon. A tagged answer is a burst: it has no reply slot. When two levers
 * reply to one beacon,
 *   - of equal strength (EQUAL), the gear changer hears neither and acknowledges nothing;
 *   - with capture (CAPTURE), it hears one and acknowledges it, and both levers take that
 *     for their own acknowledgement: it names nobody.
 * Every lever that hears a tagged answer acknowledges it, also one for another lever. At
 * equal strength (EQUAL) two acknowledgements at once spoil each other, and the gear
 * changer gives the answer up; with CAPTURE it hears one. That is how a lever is shipped.
 * -DRM_QUIET=1 is the same suite for a lever with CONFIG_REMOTE_QUIET_LEVER, which leaves
 * the answers to the others alone. What holds for only one of the two builds is under
 * QUIET below: without the option most presses that ran are shown as failed at equal
 * strength, and two levers do not get back into a new session (review of 2026-12-26).
 *
 * Every step the gear changer takes is counted against the press whose frame asked for
 * it, by the counter of that frame. So a press lost and a press run twice are both seen,
 * and accounted() fails when any press ran twice. There is no exception: a late
 * *released* may run only a press that has not run yet (actuator 14.4 and 16.2).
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
#define RADIO_LOST 8u           /* slots with no beacon: it searches, and gives the frame back */
#define LINGER_MS  3000         /* CONFIG_REMOTE_LINGER_MS */
#define PRESSES    400u
#define LEVERS     4u
/* of each row of test_print_the_numbers; -DLEVER_NUMBERS=400 for a table to quote */
#if !defined(LEVER_NUMBERS)
#define LEVER_NUMBERS 10
#endif

/* runs of test_fast_taps_and_losses; -DTAP_RUNS=2000 to look for doubles */
#if !defined(TAP_RUNS)
#define TAP_RUNS 24u
#endif

/* taps, and holds, of each cell of test_long_and_short_*; -DHOLD_NUMBERS=20000 for a table */
#if !defined(HOLD_NUMBERS)
#define HOLD_NUMBERS 300
#endif

#if defined(CONFIG_REMOTE_QUIET_LEVER)
#define QUIET 1
#else
#define QUIET 0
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
	bool tracks;            /* the radio knows when the next beacon is due */
	uint32_t heard_k;       /* the slot of the last one */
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
	bool quiet;             /* built with CONFIG_REMOTE_QUIET_LEVER */
	uint8_t press_of[4096]; /* the press of a frame, by the low bits of its counter */
	uint8_t ran[256];       /* actions the gear changer took for each press */
	uint32_t twice;         /* actions beyond the first of a press, since start() */
	uint32_t released;      /* *released* frames the gear changer took */
	uint8_t released_age;   /* the age code of the last one */
} lev[LEVERS];

static size_t levers = 2u;       /* of them in the case under way */
static int64_t second_after;     /* tally(): the other levers press so much later; 0: 0-10 ms */

static struct {
	uint32_t k;
	uint32_t busy;
	bool failed;
	enum air_mode mode;
	uint32_t spoilt;        /* answers lost to two acknowledgements at once */
	uint8_t loss;           /* %, of every frame each way */
	uint32_t burst_ms;      /* 0: each frame by itself; else the mean of a time in which
				 * every frame each way is lost, `loss` % of all time */
	bool in_burst;
	int64_t burst_t;
	uint32_t clashes;
	uint32_t drop_acks;     /* frames that arrive and are not acknowledged */
	uint32_t lose_answers;
	bool deaf;              /* the gear changer hears no reply */
	struct radiant_act_tx tx;
} air;

static int64_t now;
static uint32_t rng;
static uint32_t dice;
static struct radiant_act_kind_ops ops;
static struct {                 /* what the gear changer says instead of shifting */
	bool on;
	uint8_t state;
	uint8_t reason;
} refuse;

static struct {                 /* what the gear changer took: steps up, and down */
	uint32_t up;
	uint32_t down;
} acted;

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
	if (air.burst_ms != 0u && air.loss != 0u) {
		uint32_t clear_ms = air.burst_ms * (100u - air.loss) / air.loss;

		for (; air.burst_t < now; air.burst_t++) {
			if (step(&dice) % (air.in_burst ? air.burst_ms : clear_ms) == 0u) {
				air.in_burst = !air.in_burst;
			}
		}
		return !air.in_burst;
	}
	return step(&dice) % 100u >= air.loss;
}

/* ── The gear changer ───────────────────────────────────────────────────── */

/* The kind's own action, counted by the slot that asked for it. */
static bool counted(struct radiant_act_core *c, struct radiant_act_proc *p, uint8_t action,
		    int32_t value)
{
	for (size_t i = 0; i < levers; i++) {
		if (lev[i].l.ctl_ready && lev[i].l.ctl.slot == p->slot && !p->internal) {
			if (refuse.on) {
				radiant_act_set(c, p, refuse.state, refuse.reason, -1, -1);
				return true;
			}
			if (lev[i].ran[lev[i].press_of[p->number & 0xFFFu]]++ != 0u) {
				lev[i].twice++;
			}
			if (lev[i].runs++ == 0u) {
				lev[i].ran_t = now;
			}
			acted.up += value > 0 ? 1u : 0u;
			acted.down += value < 0 ? 1u : 0u;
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
	/* While it searches the radio takes a frame and refuses a burst. So no burst
	 * reaches a gear changer in standby. */
	if (v->out_n != 0u || (n == 24u && !v->tracks)) {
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
		v->linger = now + LINGER_MS;
		(void)rm_link_input(&v->l, now, 0u, false);
	}
}

/* As main.c's lever_answers(). */
static bool answers(const struct lever *v, const uint8_t payload[8])
{
	uint16_t slots = v->l.ctl_ready ? (uint16_t)(1u << v->l.ctl.slot) : 0u;

	return !v->quiet || rm_link_answers(slots, payload);
}

/* ── The air ────────────────────────────────────────────────────────────── */

static int64_t t_of(uint32_t k)
{
	return 1000 + (int64_t)k * SLOT_NS / 1000000;
}

static void arrive(struct lever *v)
{
	const struct rm_item *it = &v->l.q[v->l.q_head];
	bool input = v->out[0] == RADIANT_ACT_PAGE_INPUT;
	struct radiant_act_p35 h;
	bool took;

	if (input) {
		zassert_mem_equal(v->out, it->data, 8u, "the frame on the air is the first queued");
		v->press_of[it->counter & 0xFFFu] = it->press;
		/* the ids come round again; so many, for some presses never arrive */
		for (uint8_t d = 64u; d < 192u; d++) {
			v->ran[(uint8_t)(it->press + d)] = 0u;
		}
	}
	took = radiant_act_radiant_receive(&comp.core, now, v->out, v->out_n) != NULL;
	if (input && took && it->action == RADIANT_ACT_ACTION_RELEASED) {
		(void)radiant_act_p35_decode(v->out, &h);
		v->released++;
		v->released_age = h.age_code;
	}
}

static void replies(int64_t t, const bool heard[LEVERS])
{
	struct lever *r[LEVERS];
	size_t n = 0;

	for (size_t i = 0; i < levers; i++) {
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
		bool there = arrives() && !air.deaf;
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
	} else if (n > 1u) {
		size_t w = n - 1u;

		air.clashes++;
		for (size_t i = 0; i < n; i++) {
			w = r[i]->wins ? i : w;
		}
		if (air.mode == CAPTURE) {
			arrive(r[w]);
			air.busy = r[w]->out_n == 24u ? 1u : 0u;
		}
		for (size_t i = 0; i < n; i++) {
			/* captured, a burst breaks off */
			sent(r[i], air.mode == CAPTURE && (i == w || r[i]->out_n == 8u));
		}
	}
}

static void tagged(int64_t t)
{
	uint8_t buf[16];
	bool there[LEVERS];
	bool ok;
	uint32_t n = 0u;

	memcpy(buf, air.tx.packets[0], 8);
	memcpy(&buf[8], air.tx.packets[1], 8);
	for (size_t i = 0; i < levers; i++) {
		there[i] = listens(&lev[i]) && arrives();
		if (there[i] && !answers(&lev[i], buf)) {
			/* the radio drops it: neither acknowledged nor delivered */
			zassert_not_equal(lev[i].l.ctl.slot, air.tx.tagged_to, "its own answer");
			there[i] = false;
		}
		n += there[i] ? 1u : 0u;
	}
	ok = n == 1u || (n > 1u && air.mode == CAPTURE);
	air.spoilt += n > 1u && !ok ? 1u : 0u;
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
	for (size_t i = 0; i < levers; i++) {
		if (there[i]) {
			rm_link_hear(&lev[i].l, now, DEVNUM, buf, 16u);
		}
	}
}

static void slot(void)
{
	int64_t t = t_of(++air.k);

	for (size_t i = 0; i < levers; i++) {
		buttons(&lev[i], t);
		bool lost = lev[i].tracks && air.k - lev[i].heard_k > RADIO_LOST;

		lev[i].tracks = lev[i].tracks && !lost;
		if (lev[i].out_n != 0u && (lost || t - lev[i].out_t >= RADIO_GIVES_UP_MS)) {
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
		bool heard[LEVERS];
		bool sends = air.tx.npackets != 0u;
		uint8_t buf[8];

		for (size_t i = 0; i < levers; i++) {
			heard[i] = sends && listens(&lev[i]) && arrives();
		}
		memcpy(buf, air.tx.packets[0], 8);
		load();                 /* slot k + 1, before the reply to k */
		now = t + 1;
		for (size_t i = 0; i < levers; i++) {
			if (heard[i]) {
				lev[i].tracks = true;
				lev[i].heard_k = air.k;
				rm_link_hear(&lev[i].l, now, DEVNUM, buf, 8u);
			}
		}
		replies(t, heard);      /* its event comes after the message's */
	}
	for (size_t i = 0; i < levers; i++) {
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
	static struct rm_control controls[LEVERS];
	struct rm_control *c = &controls[v - lev];
	const struct rm_io io = {
		.user = v, .send_frame = send_frame, .send_burst = send_burst,
	};
	bool filled[RADIANT_ACT_SLOTS] = { false };
	bool app = false;
	uint8_t scalar[32];

	c->id = 0u;
	c->function = function;
	for (uint8_t i = 0; i < 32u; i++) {
		scalar[i] = (uint8_t)rnd(NULL, 8);
	}
	/* The rows below are taken, one of them by an app: a gear changer keeps a row for one,
	 * so without it the eighth remote finds the table full. */
	for (uint8_t i = 0; i < at; i++) {
		struct radiant_act_slot *s = &comp.core.slots[i];

		filled[i] = !s->used;
		if (filled[i]) {
			memset(s, 0, sizeof(*s));
			s->index = i;
			s->role = app ? RADIANT_ACT_ROLE_RIDER : RADIANT_ACT_ROLE_CONFIG_APP;
			s->used = true;
			app = true;
		}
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

/* `n` levers, each in its slot. */
static void start(const uint8_t *slots, size_t n)
{
	memset(&air, 0, sizeof(air));
	memset(lev, 0, sizeof(lev));
	memset(&refuse, 0, sizeof(refuse));
	levers = n;
	second_after = 0;
	rng = 0x13579BDFu;
	dice = 0x2468ACE1u;
	now = 1000;
	gear_start();
	for (size_t i = 0; i < n; i++) {
		lev[i].gone = true;
		lev[i].quiet = QUIET != 0;
	}
	for (size_t i = 0; i < n; i++) {
		lev[i].gone = false;
		pair(&lev[i], slots[i], (i & 1u) == 0u ? RADIANT_ACT_SHIFTING_FN_HARDER
						       : RADIANT_ACT_SHIFTING_FN_EASIER);
		lev[i].gone = true;
	}
	for (size_t i = 0; i < n; i++) {
		lev[i].gone = false;
	}
}

static void both(uint8_t slot_a, uint8_t slot_b)
{
	const uint8_t slots[2] = { slot_a, slot_b };

	start(slots, 2u);
}

static uint32_t shown(const struct lever *v)
{
	return v->l.n.unconfirmed + v->l.n.given_up + v->l.n.not_run;
}

static void ready(struct lever *v)
{
	v->runs = 0u;
	v->tries = 0u;
	v->inputs_ok = 0u;
}

/* Slots as long as `cond` holds: at most 10 s of them. */
#define slots_while(cond)                                                                          \
	do {                                                                                       \
		int64_t end_ = now + 10000;                                                        \
                                                                                                   \
		while (cond) {                                                                     \
			zassert_true(now < end_, "still " #cond);                                  \
			slot();                                                                    \
		}                                                                                  \
	} while (0)

/* Both pressed, `gap` ms apart, from the next slot on, and all of it over. */
static void press_both(int64_t in, int64_t gap)
{
	for (size_t i = 0; i < levers; i++) {
		ready(&lev[i]);
		lev[i].press_t = now + in + (i == 0u ? 0 : gap);
		lev[i].release_t = lev[i].press_t + HOLD_MS;
	}
	run_ms(2600);
}

static void accounted(void)
{
	for (size_t i = 0; i < levers; i++) {
		const struct rm_counts *n = &lev[i].l.n;

		zassert_equal(n->presses,
			      n->confirmed + n->unconfirmed + n->given_up + n->not_run,
			      "%zu: %u pressed, %u + %u + %u + %u", i, n->presses, n->confirmed,
			      n->unconfirmed, n->given_up, n->not_run);
		zassert_equal(lev[i].l.await_n, 0u);
		zassert_equal(lev[i].twice, 0u, "%zu: %u times a press ran again", i,
			      lev[i].twice);
	}
}

static bool in_session(const struct lever *v)
{
	return !v->l.rejoin && v->l.state == RM_READY &&
	       v->l.ctl.session_id == comp.core.session_id;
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

/* `pairs` presses 0-10 ms (or `second_after`) apart, at any phase of the beacon. `lone`: lever 0 only. */
static void tally(struct tally *t, uint32_t pairs, bool standby, bool lone)
{
	memset(t, 0, sizeof(*t));
	for (uint32_t n = 0; n < pairs; n++) {
		uint32_t failed[LEVERS];
		uint32_t expired[LEVERS];
		struct rm_counts was[LEVERS];

		for (size_t i = 0; i < levers; i++) {
			was[i] = lev[i].l.n;
			failed[i] = shown(&lev[i]);
			expired[i] = lev[i].l.n.expired;
			lev[i].wins = false;
		}
		lev[step(&dice) % levers].wins = true;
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
			int64_t in = 1 + step(&dice) % 250u;

			press_both(in, second_after != 0 ? second_after : step(&dice) % 11u);
		}
		for (size_t i = 0; i < (lone ? 1u : levers); i++) {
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
	if (QUIET) {
		zassert_equal(air.spoilt, 0u);
		zassert_equal(tl.wrong, 0u);
	} else {
		zassert_true(air.spoilt != 0u, "two acknowledgements at once");
	}
	zassert_true(pct(&tl, 100) < 60u, "%u ms", pct(&tl, 100));
}

/* Every two slots a gear changer hands out, at any phase of the beacon, awake and out of
 * standby. The last frame may be handed over just inside the second and go a beacon later. */
ZTEST(rm_levers, test_every_two_slots)
{
	for (uint8_t a = 0; a < RADIANT_ACT_SLOTS; a++) {
		for (uint8_t b = a + 1u; b < RADIANT_ACT_SLOTS; b++) {
			for (int standby = 0; standby < 2; standby++) {
				both(a, b);
				air.mode = EQUAL;
				tally(&tl, 40u, standby != 0, false);
				accounted();
				zassert_true(standby == 0 || air.clashes >= 30u, "%u", air.clashes);
				zassert_equal(tl.ran, tl.presses, "slots %u %u, standby %d: %u of %u",
					      a, b, standby, tl.ran, tl.presses);
				zassert_equal(tl.twice, 0u);
				zassert_true(!QUIET || tl.wrong == 0u);
				zassert_true(pct(&tl, 100) <= (standby != 0 ? 1030u : 240u),
					     "slots %u %u, standby %d: %u ms", a, b, standby,
					     pct(&tl, 100));
			}
		}
	}
}

/* Three and four at once. Awake every one of them runs. Out of standby no table of waits can
 * do that for all: among the slots 0-3 only 1 2 3 stay. Every press that did not run is
 * shown. */
ZTEST(rm_levers, test_three_and_four_levers)
{
	static const uint8_t sets[][LEVERS] = {
		{ 0, 1, 2 }, { 0, 1, 3 }, { 0, 2, 3 }, { 0, 1, 2, 3 }, { 1, 2, 3 }, { 5, 6, 7 },
		{ 4, 5, 6, 7 },
	};

	for (size_t k = 0; k < ARRAY_SIZE(sets); k++) {
		size_t n = sets[k][3] != 0u ? 4u : 3u;

		for (int standby = 0; standby < 2; standby++) {
			start(sets[k], n);
			air.mode = EQUAL;
			tally(&tl, 40u, standby != 0, false);
			accounted();
			zassert_equal(tl.silent, 0u);
			zassert_equal(tl.twice, 0u);
			if (standby == 0 || k < 4u) {
				zassert_equal(tl.ran, tl.presses, "set %zu, standby %d: %u of %u", k,
					      standby, tl.ran, tl.presses);
				zassert_true(!QUIET || tl.wrong == 0u);
			}
		}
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
	slots_while(v->inputs_ok == 0u);
	zassert_equal(air.clashes, 1u);
	run_ms(30);
	(void)rm_link_input(&lev[0].l, now, 0u, false);
	(void)rm_link_input(&v->l, now, 0u, false);
	slots_while(v->inputs_ok == 1u);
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
		slots_while(lev[1].tries == 0u);
		zassert_equal(air.clashes, 1u);
		zassert_true(lev[0].l.q[lev[0].l.q_head].waiting);
		gear_restart();
		if (standby != 0) {
			sleep_now();
		}
		run_ms(60);
		(void)rm_link_input(&lev[0].l, now, 0u, false);
		(void)rm_link_input(&lev[1].l, now, 0u, false);
		run_ms(8000);
		for (size_t i = 0; i < levers; i++) {
			zassert_equal(lev[i].runs, 0u, "%zu: of the old session", i);
			zassert_equal(shown(&lev[i]), 1u, "%zu: %u", i, shown(&lev[i]));
			zassert_true(rm_link_take_failed(&lev[i].l));
			zassert_equal(lev[i].l.ctl.session_id, comp.core.session_id);
			/* in standby only once a press has woken it: Request Control is a
			 * burst */
			zassert_true(!QUIET || standby != 0 || in_session(&lev[i]));
		}
		accounted();
		press_both(1, 5);
		zassert_true(!QUIET || (in_session(&lev[0]) && in_session(&lev[1])));
		zassert_equal(lev[0].runs, 1u);
		zassert_equal(lev[1].runs, 1u);
		zassert_true(!QUIET || shown(&lev[0]) + shown(&lev[1]) == 2u);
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
	slots_while(v->tries == 0u);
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
	if (QUIET) {
		zassert_equal(v->l.n.confirmed, 2u);
		zassert_equal(shown(v), 0u);
	}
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

	both(0u, 2u);
	air.loss = 0u;
	ready(v);
	air.mode = EQUAL;
	(void)rm_link_input(&lev[0].l, now, 0u, true);
	(void)rm_link_input(&v->l, now, 0u, true);
	slots_while(v->tries == 0u);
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
			bool heard[LEVERS] = { true };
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

/* The table of docs/radiant-actuator.md 14.4.1: on which beacons an input goes that nobody
 * acknowledges, handed over 1 ms before beacon 1. tools/test_lever_retry_text.py works the
 * same rows out from the text alone. */
ZTEST(rm_levers, test_the_waits_of_the_text)
{
	/* the time before beacon 1, and between two of the others */
	static const uint8_t gap_ms[4][2] = { { 250, 250 }, { 60, 60 }, { 8, 8 }, { 250, 8 } };
	static const struct {
		uint8_t slot;
		uint8_t on[4][5];
	} rows[] = {
		{ 0, { { 1, 2, 3, 4, 5 }, { 1, 2, 3, 4, 5 }, { 1, 2, 3, 4, 5 }, { 1, 2, 3, 4, 5 } } },
		{ 1, { { 1, 3, 5 }, { 1, 3, 5, 7, 9 }, { 1, 3, 5, 7, 9 }, { 1, 3, 5, 7, 9 } } },
		{ 2, { { 1, 4 }, { 1, 4, 7, 10, 13 }, { 1, 4, 7, 10, 13 }, { 1, 4, 7, 10, 13 } } },
		{ 3, { { 1, 3, 4 }, { 1, 3, 4, 8, 12 }, { 1, 5, 9, 13, 17 }, { 1, 5, 9, 13, 17 } } },
		{ 4, { { 1, 2, 4 }, { 1, 2, 4, 8, 13 }, { 1, 6, 11, 16, 21 }, { 1, 2, 7, 12, 17 } } },
		{ 5, { { 1, 2, 5 }, { 1, 2, 5, 9, 15 }, { 1, 7, 13, 19, 25 }, { 1, 2, 8, 14, 20 } } },
		{ 6, { { 1, 2, 3, 5 }, { 1, 2, 3, 5, 12 }, { 1, 8, 15, 22, 29 }, { 1, 2, 9, 16, 23 } } },
		{ 7, { { 1, 5 }, { 1, 5, 9, 13 }, { 1, 9, 17, 25, 33 }, { 1, 9, 17, 25, 33 } } },
		{ 9, { { 1, 3, 5 }, { 1, 3, 5, 7, 17 }, { 1, 11, 21, 31, 41 }, { 1, 11, 21, 31, 41 } } },
	};

	for (size_t i = 0; i < ARRAY_SIZE(rows); i++) {
		for (size_t g = 0; g < ARRAY_SIZE(gap_ms); g++) {
			struct lever *v = &lev[0];
			uint8_t page[8];
			uint8_t n = 0u;

			both(0u, 5u);
			v->l.ctl.slot = rows[i].slot; /* nobody checks the frames */
			memcpy(page, comp.core.held_frame, 8);
			page[0] = RADIANT_ACT_PAGE_STATE;
			rm_link_hear(&v->l, now, DEVNUM, page, 8u);
			now += gap_ms[g][0] - 1;
			zassert_ok(rm_link_input(&v->l, now, 0u, true));
			now += 1;
			for (uint8_t b = 1; b < 45u; b++, now += gap_ms[g][1]) {
				bool goes = v->out_n != 0u;

				rm_link_hear(&v->l, now, DEVNUM, page, 8u);
				if (goes) {
					if (n < 5u) {
						zassert_equal(b, rows[i].on[g][n],
							      "slot %u, gaps %zu, try %u: %u",
							      rows[i].slot, g, n + 1u, b);
					}
					n++;
					sent(v, false);
				}
			}
			zassert_true(n >= 5u || rows[i].on[g][n] == 0u, "slot %u, gaps %zu: %u tries",
				     rows[i].slot, g, n);
		}
	}
}

/* Rule 4 for a lever that is alone and cannot know it: its press got through out of standby
 * at the second try, and the *released* behind it lets one beacon pass. The gear changer is
 * awake by then, so that costs 8 ms of a frame that only ends the press: it has run. */
ZTEST(rm_levers, test_a_lone_released_lets_one_beacon_pass)
{
	struct lever *v = &lev[0];
	int64_t gap;

	both(0u, 1u);
	sleep_now();
	run_ms(1000);
	ready(v);
	air.deaf = true;
	v->press_t = now + 1;
	v->release_t = now + 81;
	slots_while(v->tries == 0u);
	air.deaf = false;
	slots_while(v->tries < 3u);
	zassert_equal(v->runs, 1u);
	gap = v->try_t[2] - v->try_t[1];
	printk("  the *released* %d ms after its press\n", (int)gap);
	zassert_true(gap >= 2 * 8 && gap <= 4 * 9, "%d ms", (int)gap);
	run_ms(1500);
	zassert_equal(v->runs, 1u);
	zassert_equal(shown(v), 0u);
	accounted();
}

#if QUIET
/* The gear changer restarts, and every two levers get back into its new session, although
 * both ask for page 48 and for control at the same beacons. In standby the press, made for
 * the old session, wakes nothing, and Request Control, a burst, does not get there: the
 * press is shown, and the next one does it.
 *
 * Only for quiet levers. Two that acknowledge each other's answers do not get there: see
 * test_print_the_rejoin. */
ZTEST(rm_levers, test_every_two_slots_after_a_restart)
{
	uint32_t again = 0u;

	for (uint8_t a = 0; a < RADIANT_ACT_SLOTS; a++) {
		for (uint8_t b = a + 1u; b < RADIANT_ACT_SLOTS; b++) {
			for (uint32_t n = 0; n < 12u; n++) {
				bool standby = (n & 1u) != 0u;
				int64_t t0;

				if (n == 0u) {
					both(a, b);
					air.mode = EQUAL;
				}
				run_ms(1000 + n * 37);
				gear_restart();
				if (standby) {
					sleep_now();
				}
				t0 = now;
				for (size_t i = 0; i < levers; i++) {
					ready(&lev[i]);
					lev[i].press_t = now + 1;
					lev[i].release_t = now + 81;
				}
				while (!in_session(&lev[0]) || !in_session(&lev[1])) {
					zassert_true(now - t0 < 4500, "slots %u %u, standby %d", a, b,
						     standby);
					slot();
					if (now - t0 < 1500) {
						continue;
					}
					for (size_t i = 0; i < levers; i++) {
						if (!in_session(&lev[i])) {
							zassert_true(standby, "slots %u %u", a, b);
							zassert_true(shown(&lev[i]) != 0u);
							again++;
							t0 = now;
							lev[i].press_t = now + 1;
							lev[i].release_t = now + 81;
							run_ms(20);
						}
					}
				}
				run_ms(3000);
				accounted();
			}
		}
	}
	/* one more press of each, in the half of the runs that is in standby */
	zassert_true(again <= RADIANT_ACT_SLOTS * (RADIANT_ACT_SLOTS - 1u) * 6u, "%u", again);
}
#endif

/* What the radio gives back with no beacon heard since the hand-over never went. It is no
 * try: it goes again at once, and the waits still count from the tries that did go. */
ZTEST(rm_levers, test_a_frame_given_back_unsent_is_no_try)
{
	struct lever *v = &lev[0];
	const struct rm_item *it;
	uint8_t page[8];

	both(2u, 5u);
	memcpy(page, comp.core.held_frame, 8);
	page[0] = RADIANT_ACT_PAGE_STATE;
	rm_link_hear(&v->l, now, DEVNUM, page, 8u);
	zassert_ok(rm_link_input(&v->l, now, 0u, true));
	it = &v->l.q[v->l.q_head];
	for (int i = 0; i < 3; i++) {
		zassert_equal(v->out_n, 8u);
		now += 70;
		sent(v, false);
		zassert_equal(v->out_n, 8u, "again at once");
		zassert_equal(it->tries, 0u);
	}
	now += 40;
	rm_link_hear(&v->l, now, DEVNUM, page, 8u);
	sent(v, false);                 /* behind a beacon: a try */
	zassert_equal(it->tries, 1u);
	for (int i = 0; i < 2; i++) {
		zassert_equal(v->out_n, 0u, "slot 2 lets two beacons pass");
		now += 250;
		rm_link_hear(&v->l, now, DEVNUM, page, 8u);
	}
	zassert_equal(v->out_n, 8u);
	now += 70;
	sent(v, false);
	zassert_equal(v->out_n, 8u, "not two more");
	zassert_equal(it->tries, 1u);
	/* and never past its second */
	for (int i = 0; i < 10; i++) {
		now += 70;
		if (v->out_n != 0u) {
			sent(v, false);
		}
	}
	zassert_equal(v->out_n, 0u);
	zassert_equal(v->l.n.given_up, 1u);
	zassert_equal(v->l.q_n, 0u);
}

/* The question for page 48 with no gear changer there: it ends too, else the channel would
 * stay open for good. */
ZTEST(rm_levers, test_a_question_given_back_unsent_ends)
{
	struct lever *v = &lev[0];

	both(1u, 5u);
	v->l.ctl.have_session = false;
	zassert_equal(rm_link_input(&v->l, now, 0u, true), -EAGAIN);
	zassert_equal(v->out[0], RADIANT_ACT_PAGE_REQUEST);
	for (int i = 0; i < 20; i++) {
		now += 200;
		if (v->out_n != 0u) {
			sent(v, false);
		}
	}
	zassert_equal(v->l.q_n, 0u);
	zassert_equal(shown(v), 1u);
}

/* A command that waits does not hold up a press. */
ZTEST(rm_levers, test_a_press_does_not_wait_behind_a_command)
{
	struct lever *v = &lev[1];

	both(0u, 6u);
	gear_restart();
	ready(v);
	v->press_t = now + 1;
	v->release_t = now + 81;
	slots_while(!v->l.rejoin || !v->l.busy || v->out_n != 24u);
	air.deaf = true;
	slots_while(!v->l.q[v->l.q_head].waiting);
	air.deaf = false;
	zassert_equal(v->l.q[v->l.q_head].kind, RM_ITEM_COMMAND);
	ready(v);
	v->press_t = now + 1;
	v->release_t = now + 81;
	run_ms(1500);
	zassert_equal(v->runs, 1u);
	zassert_true(v->ran_t - v->pressed_t <= 25, "%d ms", (int)(v->ran_t - v->pressed_t));
	zassert_true(in_session(v));
	accounted();
}

/* What the gear changer says of a press it does not run, and what the rider sees. */
ZTEST(rm_levers, test_a_refused_press_is_shown)
{
	static const struct {
		uint8_t state;
		uint8_t reason;
		bool shown;
	} rows[] = {
		{ RADIANT_ACT_BLOCKED, RADIANT_ACT_R_BUSY, true },
		{ RADIANT_ACT_BLOCKED, RADIANT_ACT_R_PROTECTION, true },
		{ RADIANT_ACT_BLOCKED, RADIANT_ACT_R_OVERRIDDEN, true },
		{ RADIANT_ACT_FAILED, RADIANT_ACT_R_MEMBER_MISSING, true },
		{ RADIANT_ACT_REJECTED, RADIANT_ACT_R_NOT_PERMITTED, true },
		{ RADIANT_ACT_EXPIRED, RADIANT_ACT_R_NONE, true },
		{ RADIANT_ACT_CANCELLED, RADIANT_ACT_R_NONE, true },
		{ RADIANT_ACT_BLOCKED, RADIANT_ACT_R_AT_LIMIT, false },
		{ RADIANT_ACT_COMPLETED, RADIANT_ACT_R_NONE, false },
		{ RADIANT_ACT_ACCEPTED, RADIANT_ACT_R_NONE, false },
	};
	struct lever *v = &lev[1];

	both(0u, 1u);
	for (size_t k = 0; k < ARRAY_SIZE(rows); k++) {
		for (int way = 0; way < 3; way++) {
			struct rm_counts was = v->l.n;

			if (way == 2 && rows[k].state == RADIANT_ACT_EXPIRED) {
				continue; /* a *released* has no age of its own */
			}
			ready(v);
			refuse.on = true;
			refuse.state = rows[k].state;
			refuse.reason = rows[k].reason;
			v->press_t = now + 1;
			v->release_t = now + 81;
			/* 1: the acknowledgement is lost, and the answer comes first */
			air.drop_acks = way == 1 ? 1u : 0u;
			if (way == 2) {
				/* the other lever's acknowledgement: the *released* is the tap */
				air.mode = CAPTURE;
				lev[0].wins = true;
				(void)rm_link_input(&lev[0].l, now, 0u, true);
				(void)rm_link_input(&v->l, now, 0u, true);
				v->press_t = 0;
				run_ms(60);
				zassert_equal(v->inputs_ok, 1u);
			}
			run_ms(1500);
			(void)rm_link_input(&lev[0].l, now, 0u, false);
			refuse.on = false;
			run_ms(1500);
			zassert_equal(v->l.n.not_run - was.not_run, rows[k].shown ? 1u : 0u,
				      "row %zu way %d", k, way);
			zassert_equal(v->l.n.confirmed - was.confirmed, rows[k].shown ? 0u : 1u,
				      "row %zu way %d", k, way);
			zassert_equal(v->l.n.unconfirmed + v->l.n.given_up,
				      was.unconfirmed + was.given_up);
			zassert_equal(rm_link_take_failed(&v->l), rows[k].shown);
			(void)rm_link_take_failed(&lev[0].l);
			zassert_equal(v->runs, 0u);
			accounted();
			air.mode = EQUAL;
		}
	}
}

/* The gear changer hears nothing of a tap for its whole second, and then everything again,
 * with the *released* still inside its own second. The rider saw that the press failed: it
 * does not run. */
ZTEST(rm_levers, test_a_press_given_up_does_not_run)
{
	struct lever *v = &lev[0];

	for (uint8_t at = 0; at < 4u; at++) {
		/* given up on each millisecond of a slot, 1000 of them after the press too */
		for (int64_t in = 1; in <= 9; in++) {
			int64_t hold = 20 + (in - 1) * 120;
			uint32_t given_up;

			both(at, 5u);
			ready(v);
			given_up = v->l.n.given_up;
			air.deaf = true;
			v->press_t = now + in;
			v->release_t = v->press_t + hold;
			slots_while(v->l.n.given_up == given_up);
			zassert_true(rm_link_take_failed(&v->l));
			air.deaf = false;
			run_ms(2000);
			zassert_equal(v->runs, 0u, "slot %u, %d ms", at, (int)hold);
			zassert_false(rm_link_busy(&v->l));
			accounted();
			/* let go in the millisecond it is given up */
			ready(v);
			given_up = v->l.n.given_up;
			(void)rm_link_input(&v->l, now, 0u, true);
			air.deaf = true;
			slots_while(v->l.n.given_up == given_up);
			v->l.press_t0[0] = now - RM_INPUT_MAX_AGE_MS;
			(void)rm_link_input(&v->l, now, 0u, false);
			air.deaf = false;
			run_ms(2000);
			zassert_equal(v->runs, 0u, "slot %u", at);
			accounted();
		}
	}
}

/* The press ran, and neither its acknowledgement nor its answer came back in its whole
 * second. The lever gives it up, and its *released* still reaches the gear changer, once,
 * with an age past the maximum, so that it can only end the press (actuator 14.4.1). */
ZTEST(rm_levers, test_a_press_that_ran_is_released)
{
	struct lever *v = &lev[0];

	for (int queued = 0; queued < 2; queued++) {
		uint32_t released;

		both(0u, 1u);
		ready(v);
		air.drop_acks = UINT32_MAX;
		air.lose_answers = UINT32_MAX;
		v->press_t = now + 1;
		v->release_t = v->press_t + (queued != 0 ? 700 : 1200);
		slots_while(v->l.n.given_up == 0u);
		zassert_equal(v->runs, 1u);
		air.drop_acks = 0u;
		air.lose_answers = 0u;
		released = v->released;
		run_ms(1500);
		zassert_equal(v->released, released + 1u, "%u", v->released - released);
		zassert_true(v->released_age * 100 > RM_INPUT_MAX_AGE_MS, "%u", v->released_age);
		zassert_equal(v->runs, 1u);
		accounted();
	}
}

/* A press while the component wants the description again, or has refused this lever. */
ZTEST(rm_levers, test_a_press_without_a_link_is_shown)
{
	static const enum rm_state none[] = { RM_JOINING, RM_FAILED };
	struct lever *v = &lev[0];
	uint32_t n = 0u;

	both(0u, 1u);
	gear_restart();
	comp.core.slots[0].desc_have = 0u;
	comp.core.slots[0].has_desc_rev = false;
	v->press_t = now + 1;
	v->release_t = now + 81;
	while (v->l.state != RM_JOINING) {
		slot();
		zassert_true(++n < 1000u);
	}
	run_ms(1);
	(void)rm_link_take_failed(&v->l);
	n = v->l.n.given_up;
	for (size_t i = 0; i < ARRAY_SIZE(none); i++) {
		v->l.state = none[i];
		zassert_equal(rm_link_input(&v->l, now, 0u, true), -ENOTCONN);
		(void)rm_link_input(&v->l, now, 0u, false);
		zassert_equal(v->l.n.given_up, n + 1u + i);
		zassert_true(rm_link_take_failed(&v->l));
	}
	/* no pairing: a new one that is under way, or that failed */
	v->l.p.valid = 0u;
	for (size_t i = 0; i < ARRAY_SIZE(none); i++) {
		v->l.state = none[i];
		zassert_equal(rm_link_input(&v->l, now, 0u, true), -ENOTCONN);
		zassert_false(rm_link_take_failed(&v->l));
	}
	zassert_equal(v->l.n.given_up, n + 2u);
	v->l.p.valid = 1u;
	v->l.state = RM_JOINING;
	run_ms(8000);
	zassert_true(in_session(v), "state %d", v->l.state);
	accounted();
}

/* Ten taps a second, every one of them acknowledged by another component's radio and
 * answered by nobody: the lever follows them all, five at once at the most. */
ZTEST(rm_levers, test_fast_taps_without_an_answer)
{
	struct lever *v = &lev[0];
	uint8_t most = 0u;
	int64_t t;

	both(0u, 1u);
	air.mode = CAPTURE;
	lev[1].wins = true;
	ready(v);
	t = now + 1;
	for (int i = 0; i < 20; i++, t += 100) {
		while (now < t) {
			slot();
			most = MAX(most, v->l.await_n);
		}
		(void)rm_link_input(&lev[1].l, now, 0u, true);
		(void)rm_link_input(&v->l, now, 0u, true);
		while (now < t + 50) {
			slot();
			most = MAX(most, v->l.await_n);
		}
		(void)rm_link_input(&lev[1].l, now, 0u, false);
		(void)rm_link_input(&v->l, now, 0u, false);
	}
	run_ms(2000);
	printk("  %u taps followed at once\n", most);
	zassert_true(most >= 4u && most < RM_AWAIT, "%u", most);
	zassert_equal(v->l.n.unconfirmed + v->l.n.confirmed, 20u);
	accounted();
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

	for (uint32_t seed = 0; seed < 40u; seed++) {
		uint8_t a = (uint8_t)(seed % 3u);

		both(a, (uint8_t)(a + 1u + seed % 2u));
		dice += seed * 0x9E3779B1u;
		for (uint32_t n = 0; n < 40u; n++) {
			uint32_t was[2] = { shown(&lev[0]), shown(&lev[1]) };
			uint32_t d = step(&dice);

			air.loss = (uint8_t)((d >> 8) % 60u);
			air.mode = (d & 1u) != 0u ? EQUAL : CAPTURE;
			/* a quiet lever beside one that is not, too */
			lev[1].quiet = QUIET && (d & 2u) != 0u;
			lev[0].wins = (d & 4u) != 0u;
			lev[1].wins = !lev[0].wins;
			if ((d & 0x18u) == 0u) {
				sleep_now();
			}
			for (size_t i = 0; i < levers; i++) {
				ready(&lev[i]);
				lev[i].press_t = now + 1 + (i == 0u ? 0 : (d >> 16) % 30u);
				lev[i].release_t = lev[i].press_t + 20 + (d >> 20) % 400u;
			}
			if ((d & 0xE0u) == 0u) {
				run_ms((d >> 12) % 500u);
				gear_restart();
			}
			run_ms(5000);
			for (size_t i = 0; i < levers; i++) {
				zassert_equal(lev[i].press_t, 0);
				twice += lev[i].runs > 1u ? 1u : 0u;
				ran += lev[i].runs != 0u ? 1u : 0u;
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
	printk("  3200 presses: %u ran, %u shown, %u twice, %u in silence\n", ran, told, twice,
	       silent);
	zassert_equal(twice, 0u);
	zassert_equal(silent, 0u);
}

/* 0: no entry, 1: a long press, 2: a double press, 3: both. */
static void tap_map(uint8_t which)
{
	static const uint8_t pat[2] = { RADIANT_ACT_PAT_LONG, RADIANT_ACT_PAT_DOUBLE };
	static const uint8_t fn[2] = { RADIANT_ACT_SHIFTING_FN_HARDER,
				       RADIANT_ACT_SHIFTING_FN_EASIER };

	for (uint8_t i = 0; i < 4u; i++) {
		memcpy(comp.core.input_map[i],
		       ((const uint8_t[5]){ (uint8_t)(pat[i / 2u] << 6 |
						      RADIANT_ACT_SEL_FUNCTION << 4 |
						      RADIANT_ACT_SLOT_ANY),
					    fn[i % 2u], 0xFF, RADIANT_ACT_A_STEP,
					    i % 2u == 0u ? 1u : 0xFFu }), 5);
	}
	comp.core.map_used = (uint16_t)((which & 1u) * 0x3u | (which >> 1) * 0xCu);
}

/* Taps and holds close after one another, so that a frame of one press is still on its way
 * when the next begins: with losses, restarts and standby as above, and with no map entry, a
 * long press entry or a double press entry. No press runs twice. */
ZTEST(rm_levers, test_fast_taps_and_losses)
{
	uint32_t presses = 0u;
	uint32_t ran = 0u;
	uint32_t twice = 0u;

	for (uint32_t seed = 0; seed < TAP_RUNS; seed++) {
		uint8_t a = (uint8_t)(seed % 3u);

		both(a, (uint8_t)(a + 1u + seed % 2u));
		dice += seed * 0x9E3779B1u;
		tap_map(seed % 4u);
		for (uint32_t n = 0; n < 12u; n++) {
			uint32_t d = step(&dice);
			uint32_t gap = 1u + (d >> 24);

			/* no loss at all in one of four */
			air.loss = (d & 0x300u) == 0u ? 0u : (uint8_t)((d >> 10) % 60u);
			air.burst_ms = (d & 0x8000u) != 0u ? 200u : 0u;
			air.in_burst = false;
			air.burst_t = now;
			air.mode = (d & 1u) != 0u ? EQUAL : CAPTURE;
			lev[0].wins = (d & 4u) != 0u;
			lev[1].wins = !lev[0].wins;
			if ((d & 0x18u) == 0u) {
				sleep_now();
			}
			memset(&acted, 0, sizeof(acted));
			for (uint32_t end = 0; end < 20u;) {
				for (size_t i = 0; i < levers; i++) {
					if (lev[i].press_t == 0 && lev[i].release_t == 0) {
						lev[i].press_t = now + 20 + step(&dice) % gap;
						lev[i].release_t = lev[i].press_t + 20 +
							step(&dice) %
							((step(&dice) & 7u) == 0u ? 1200u : gap);
						end++;
						presses++;
					}
				}
				slot();
				if ((d & 0xE0u) == 0u && step(&dice) % 400u == 0u) {
					gear_restart();
					tap_map(seed % 4u);
				}
			}
			air.loss = 0u;
			run_ms(6000);
			ran += acted.up + acted.down;
			for (size_t i = 0; i < levers; i++) {
				twice += lev[i].twice;
				lev[i].twice = 0u;
			}
			accounted();
		}
	}
	printk("  %u fast presses: %u ran, %u ran again\n", presses, ran, twice);
	zassert_true(ran > presses / 4u && ran <= presses, "%u of %u", ran, presses);
	zassert_equal(twice, 0u);
}

/* The numbers, with frames lost at random as well (each way). Nothing is asserted.
 * `quiet`: the levers that leave each other's answers alone, a bit each. A lone lever has
 * nobody to leave anything to: its rows are for both. */
ZTEST(rm_levers, test_print_the_numbers)
{
	static const uint8_t losses[] = { 0, 1, 5, 10, 20 };
	static const uint8_t pairs[][2] = { { 0, 1 }, { 1, 2 }, { 2, 3 }, { 1, 3 } };
	char what[64];

	for (uint8_t a = 0; a < 4u; a++) {
		for (int standby = 0; standby < 2; standby++) {
			for (size_t k = 0; k < ARRAY_SIZE(losses); k++) {
				both(a, (a + 1u) % 4u);
				air.loss = losses[k];
				tally(&tl, LEVER_NUMBERS, standby != 0, true);
				snprintk(what, sizeof(what), "lone slot %u %s %u %%", a,
					 standby != 0 ? "standby" : "awake", losses[k]);
				print_tally(what, &tl);
			}
		}
	}
	for (int how = 0; how < 8; how++) {
		enum air_mode mode = (how & 1) != 0 ? CAPTURE : EQUAL;
		bool standby = (how & 2) != 0;
		int64_t after = (how & 4) != 0 ? 1000 : 0;

		for (size_t p = 0; p < (LEVER_NUMBERS >= 400 && after == 0 ? 4u : 1u); p++) {
			for (size_t k = 0; k < ARRAY_SIZE(losses); k++) {
				for (uint8_t quiet = 0; quiet < 4u; quiet += quiet == 1u ? 2u : 1u) {
					both(pairs[p][0], pairs[p][1]);
					air.mode = mode;
					air.loss = losses[k];
					second_after = after;
					lev[0].quiet = (quiet & 1u) != 0u;
					lev[1].quiet = (quiet & 2u) != 0u;
					tally(&tl, LEVER_NUMBERS, standby, false);
					snprintk(what, sizeof(what), "%s %s %u %u %s%u %% quiet %u",
						 mode == EQUAL ? "equal" : "capture",
						 standby ? "standby" : "awake", pairs[p][0],
						 pairs[p][1], after != 0 ? "+1 s " : "", losses[k],
						 quiet);
					print_tally(what, &tl);
				}
			}
		}
	}
}

/* How two levers get back into the session of a gear changer that restarted, for every
 * two slots, 30 s for each restart. A lever that is done and not in it presses again, and
 * one that still asks does so 2 s after its last press.
 * Nothing is asserted: levers that are not quiet do not get there at equal strength, and
 * keep their radio on meanwhile. */
ZTEST(rm_levers, test_print_the_rejoin)
{
	uint8_t last = LEVER_NUMBERS >= 400 ? RADIANT_ACT_SLOTS : 3u;

	for (int how = 0; how < 8; how++) {
		bool standby = (how & 1) != 0;
		bool quiet = (how & 2) != 0;
		enum air_mode mode = (how & 4) != 0 ? CAPTURE : EQUAL;
		uint32_t restarts = 0u;
		uint32_t stuck = 0u;
		int64_t worst = 0;

		for (uint8_t a = 0; a < last; a++) {
			for (uint8_t b = a + 1u; b < last; b++) {
				both(a, b);
				air.mode = mode;
				lev[0].quiet = quiet;
				lev[1].quiet = quiet;
				for (uint32_t n = 0; n < MAX(LEVER_NUMBERS / 20u, 1u); n++) {
					int64_t t0;

					lev[n & 1u].wins = true;
					lev[~n & 1u].wins = false;
					run_ms(1000 + n * 37);
					gear_restart();
					if (standby) {
						sleep_now();
					}
					t0 = now;
					while ((!in_session(&lev[0]) || !in_session(&lev[1])) &&
					       now - t0 < 30000) {
						for (size_t i = 0; i < levers; i++) {
							if (!in_session(&lev[i]) &&
							    (!rm_link_busy(&lev[i].l) ||
							     now - lev[i].pressed_t >= 2000)) {
								lev[i].press_t = now + 1;
								lev[i].release_t = now + 81;
							}
						}
						slot();
					}
					restarts++;
					if (now - t0 >= 30000) {
						stuck++;
						both(a, b); /* from the beginning */
						air.mode = mode;
						lev[0].quiet = quiet;
						lev[1].quiet = quiet;
						continue;
					}
					worst = MAX(worst, now - t0);
					run_ms(3000);
				}
			}
		}
		printk("  rejoin, %s, %s, %s: %u of %u not there after 30 s, the others in at most "
		       "%d ms\n", mode == EQUAL ? "equal" : "capture", standby ? "standby" : "awake",
		       quiet ? "quiet" : "not quiet", stuck, restarts, (int)worst);
	}
}

/* ── A long press entry: taps and holds ─────────────────────────────────── */

struct gestures {
	uint32_t as_short;
	uint32_t as_long;
	uint32_t nothing;
	uint32_t twice;
	uint32_t silent;        /* nothing ran, and nothing was shown */
};

/* Rules for a change here, fixed 2026-12-26 before the first run, with HOLD_NUMBERS=20000:
 *   1. standby, no loss: at most 0.5 % of the holds run as a tap;
 *   2. no tap runs as a long press without loss, and in no cell more than before;
 *   3. in no cell more taps run nothing than before, beyond noise (3 sigma);
 *   4. awake, holds are in no cell worse than before, beyond noise.
 *
 * HOLD_NUMBERS presses of `lo` to `hi` ms on one lever. A press is one step up and a long
 * press (500 ms) one down. The same presses for every version of the code. */
static struct gestures gestures(bool standby, uint8_t loss, uint32_t burst_ms, uint32_t lo,
				uint32_t hi)
{
	static const uint8_t at[1] = { 0u };
	struct gestures g = { 0 };
	uint32_t plan = 0x1F2E3D4Cu + lo;

	start(at, 1u);
	memcpy(comp.core.input_map[0],
	       ((const uint8_t[5]){ 0u, 0u, 0xFF, RADIANT_ACT_A_STEP, 1u }), 5);
	memcpy(comp.core.input_map[1],
	       ((const uint8_t[5]){ RADIANT_ACT_PAT_LONG << 6, 0u, 0xFF, RADIANT_ACT_A_STEP,
				    0xFF }), 5);
	comp.core.map_used = 3u;
	for (uint32_t n = 0; n < HOLD_NUMBERS; n++) {
		uint32_t failed;

		air.loss = 0u;
		run_ms(400);
		if (standby) {
			sleep_now();
			run_ms(600);
		}
		air.loss = loss;
		air.burst_ms = burst_ms;
		/* any part of a burst: how it was 5 s ago does not matter */
		air.in_burst = step(&dice) % 100u < loss;
		air.burst_t = now;
		ready(&lev[0]);
		memset(&acted, 0, sizeof(acted));
		(void)rm_link_take_failed(&lev[0].l);
		failed = shown(&lev[0]);
		lev[0].press_t = now + 1 + step(&plan) % 250u;
		lev[0].release_t = lev[0].press_t + lo + step(&plan) % (hi - lo + 1u);
		run_ms(2600);
		if (acted.up + acted.down > 1u) {
			g.twice++;
		} else if (acted.up != 0u) {
			g.as_short++;
		} else if (acted.down != 0u) {
			g.as_long++;
		} else {
			g.nothing++;
			g.silent += shown(&lev[0]) == failed ? 1u : 0u;
		}
	}
	printk("  %s %2u %% %s %3u-%3u ms: short %5u long %5u nothing %4u (not shown %3u) twice %u\n",
	       standby ? "standby" : "awake  ", loss, burst_ms != 0u ? "bursts" : "single", lo, hi,
	       g.as_short, g.as_long, g.nothing, g.silent, g.twice);
	zassert_equal(g.twice, 0u);
	accounted();
	return g;
}

static void long_and_short(bool standby)
{
	static const struct {
		uint8_t loss;
		uint16_t burst_ms;
	} cells[] = { { 0, 0 }, { 5, 0 }, { 10, 0 }, { 20, 0 }, { 5, 200 }, { 10, 200 }, { 20, 200 } };
	struct gestures tap0 = { 0 };
	struct gestures hold0 = { 0 };

	for (size_t i = 0; i < ARRAY_SIZE(cells); i++) {
		struct gestures tap = gestures(standby, cells[i].loss, cells[i].burst_ms, 80u, 250u);
		struct gestures hold = gestures(standby, cells[i].loss, cells[i].burst_ms, 500u, 900u);

		if (cells[i].loss == 0u) {
			tap0 = tap;
			hold0 = hold;
		}
	}
	zassert_equal(tap0.as_short, HOLD_NUMBERS, "every tap is one");
	zassert_equal(hold0.as_short + hold0.as_long, HOLD_NUMBERS);
	/* 1 %: a hold within a slot of 500 ms may be either */
	zassert_true(hold0.as_short * 100u <= HOLD_NUMBERS, "%u of %u holds ran as a tap",
		     hold0.as_short, HOLD_NUMBERS);
}

ZTEST(rm_levers, test_long_and_short_awake)
{
	long_and_short(false);
}

/* In standby the *pressed* arrives up to 250 ms after the press, and what follows it at
 * once: a hold of 500 ms looks 250 ms shorter. */
ZTEST(rm_levers, test_long_and_short_standby)
{
	long_and_short(true);
}
