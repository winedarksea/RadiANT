/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/equipment/tests/grid - a component on the standby grid (120 Hz, each
 * page repeated over a step of 30 slots) and a controller whose channel is at
 * 8190 counts, so that it hears one slot in 30 and always the same one.
 * Every test runs at all 30 phases, each with a controller whose reply goes
 * in the slot it has just heard and with one whose host is a beacon late.
 *
 * The air here is not "every message is heard", which is what hid both
 * faults of 2026-12-22 (a page 60 result in one slot, a page 48 and a tagged
 * answer in one slot). It is, per slot k at k * 8.3313 ms:
 *   - the payload for slot k + 1 is loaded at slot k's beacon (EVENT_TX),
 *     before the reply to slot k has arrived;
 *   - a one-frame reply arrives 3 ms after its beacon, a 3-packet command
 *     burst 9 ms after it;
 *   - a tagged answer is a 2-packet burst: heard, it is over in its slot;
 *     not heard, the radio tries five times, the next slot has no beacon,
 *     and the host learns of the failure and loads the slot after it.
 * The *_lossy tests lose whole messages on top of that (air.lossy).
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md
 * 13.1, 13.3, 14.3, 15.1, 28.1; docs/radiant-shifting.md 3.6.1, 5.1). No
 * ANT+ document was read for it.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_core.h>
#include <radiant/radiant_act_shifting.h>
#include <radiant/radiant_profile_actuator.h>

#include "eq_gpair.h"
#include "rm_link.h"

#define PHASES    30u
#define DEVNUM    0x5151u
#define SLOT_NS   8331298LL    /* 273 / 32768 s */

struct comp {
	struct radiant_act_core core;
	struct radiant_act_shifting gc;
	struct radiant_act_shifting_config sc;
	struct radiant_act_config cfg;
};

static struct comp comp;
static struct rm_link l;
static struct eq_gpair gp;
static uint32_t rng;
static int64_t now;

/* The controller under test: what it does with a message, and what it gives
 * for the next reply slot (0, 8 or 24 bytes). */
struct listener {
	void (*hear)(const uint8_t *data, size_t len);
	uint8_t (*take)(uint8_t out[24]);
	void (*sent)(bool ok);
	void (*tick)(void);
};
static const struct listener *who;

static struct {
	uint32_t k;             /* the slot on the air */
	uint32_t skip;          /* slots a failing burst still covers */
	uint32_t phase;
	bool every_slot;        /* a channel at 273 counts instead */
	bool late_host;         /* replies a heard beacon late */
	bool lossy;             /* loses() */
	uint32_t n_beacons;     /* page 60 frame 0s that came by */
	uint32_t n_last;        /* and last key frames */
	int64_t result_t;       /* when the window's result was heard */
	int64_t gap_t;          /* the last page 60 frame 0 heard, */
	int64_t gap;            /* and the longest time without one */
	struct radiant_act_tx tx;
	uint8_t reply[24];
	uint8_t reply_len;
	uint32_t failed_bursts;
	uint32_t stale60;       /* page 60 after its window and result */
	bool no48;              /* page 48 is missed until it is asked for */
} air;

static uint32_t rnd(void *user, uint8_t bits)
{
	(void)user;
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return bits >= 32 ? rng : (rng & ((1u << bits) - 1u));
}

static void scalar(uint8_t out[32])
{
	for (int i = 0; i < 32; i++) {
		out[i] = (uint8_t)rnd(NULL, 8);
	}
}

static void load(void)
{
	radiant_act_advance(&comp.core, now);
	radiant_act_radiant_slot(&comp.core, now, &air.tx);
	if (!comp.cfg.x_auth && air.tx.npackets == 1u &&
	    air.tx.page == RADIANT_ACT_PAGE_PAIRING &&
	    comp.core.s28.win == RADIANT_ACT_WIN_NONE) {
		air.stale60++;
	}
}

static void component_start(bool x_auth, uint8_t type)
{
	static const struct radiant_act_io io = { .random = rnd };

	memset(&comp, 0, sizeof(comp));
	memset(&air, 0, sizeof(air));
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
	comp.cfg.x_auth = x_auth;
	zassert_ok(radiant_act_core_init(&comp.core, &comp.cfg, &radiant_act_shifting_ops,
					 &comp.gc, &io, now));
	radiant_act_shifting_start(&comp.core);
	load();
}

static void start(uint32_t phase, bool late_host, bool x_auth, uint8_t type)
{
	rng = 0x13579BDFu + phase * 0x01000193u;
	now = 1000;
	component_start(x_auth, type);
	air.phase = phase;
	air.late_host = late_host;
}

static int64_t t_of(uint32_t k)
{
	return 1000 + (int64_t)k * SLOT_NS / 1000000;
}

/* The controller's reply in the slot of the beacon at `t`. */
static void reply(int64_t t)
{
	if (air.reply_len == 8u) {
		now = t + 3;
		if (air.reply[0] == RADIANT_ACT_PAGE_REQUEST) {
			air.no48 = false;
		}
		(void)radiant_act_radiant_receive(&comp.core, now, air.reply, 8);
	} else if (air.reply_len == 24u) {
		now = t + 9;
		(void)radiant_act_radiant_receive(&comp.core, now, air.reply, 24);
	}
	if (air.reply_len != 0u) {
		air.reply_len = 0u;
		who->sent(true);
	}
}

/*
 * The air of the bench of 2026-12-22 (frame 0 gaps to 4.1 s), regular and a
 * little worse. Only every third page 60 frame 0 is heard, the first after
 * more than 4 s; from then on the last key frame comes through the fourth
 * time, so the keys take more than 12 s; and no page 48 until 6 s after the
 * window's result, so the first command after it is that late.
 */
static bool loses(const uint8_t *page)
{
	struct radiant_act_pair_decoded f;

	if (page[0] == RADIANT_ACT_PAGE_DISCOVERY) {
		return air.result_t == 0 || now - air.result_t < 6000;
	}
	if (page[0] != RADIANT_ACT_PAGE_PAIRING) {
		return false;
	}
	radiant_act_pair_decode(page, &f);
	if (f.frame == RADIANT_ACT_PF_BEACON) {
		if (++air.n_beacons % 3u != 0u) {
			return true;
		}
		air.gap = MAX(air.gap, now - air.gap_t);
		air.gap_t = now;
	} else if (f.frame == RADIANT_ACT_PF_KEY && f.index == 6u) {
		return air.n_beacons >= 3u && ++air.n_last < 4u;
	} else if (f.frame == RADIANT_ACT_PF_RESULT && air.result_t == 0) {
		air.result_t = now;
	}
	return false;
}

static void slot(void)
{
	int64_t t;
	bool heard;
	uint8_t buf[16];
	uint8_t n;

	air.k++;
	t = t_of(air.k);
	heard = air.every_slot || air.k % PHASES == air.phase;
	now = t;
	if (air.skip != 0u) {
		/* the end of a burst nobody took: no beacon in this slot */
		if (--air.skip == 0u) {
			air.failed_bursts++;
			now = t + 7;
			(void)radiant_act_tagged_failed(&comp.core, &air.tx);
			load();
		}
		who->tick();
		return;
	}
	n = air.tx.npackets;
	memcpy(buf, air.tx.packets[0], 8);
	if (n == 2u) {
		memcpy(&buf[8], air.tx.packets[1], 8);
		if (!heard) {
			air.skip = 1u;
			who->tick();
			return;
		}
	}
	if (heard && n == 1u && air.lossy && loses(buf)) {
		heard = false;
	}
	if (n == 1u && air.no48 && buf[0] == RADIANT_ACT_PAGE_DISCOVERY) {
		heard = false;
	}
	load();                         /* slot k + 1, before the reply to k */
	if (heard && n != 0u) {
		if (air.late_host) {
			reply(t);
		}
		now = t + (n == 2u ? 6 : 1);
		who->hear(buf, 8u * n);
		if (air.reply_len == 0u) {
			air.reply_len = who->take(air.reply);
		}
		if (!air.late_host) {
			reply(t);
		}
	}
	who->tick();
}

static void run_ms(int64_t ms)
{
	for (int64_t end = now + ms; now < end;) {
		slot();
	}
}

/* ── The lever: rm_link over this air ───────────────────────────────────── */

static uint8_t lever_out[24];
static uint8_t lever_len;

static int lever_frame(void *user, const uint8_t frame[8])
{
	(void)user;
	if (lever_len != 0u) {
		return -EBUSY;
	}
	memcpy(lever_out, frame, 8);
	lever_len = 8u;
	return 0;
}

static int lever_burst(void *user, const uint8_t burst[24])
{
	(void)user;
	if (lever_len != 0u) {
		return -EBUSY;
	}
	memcpy(lever_out, burst, 24);
	lever_len = 24u;
	return 0;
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
};
static const struct rm_io RM_IO = {
	.send_frame = lever_frame, .send_burst = lever_burst,
};
static const struct rm_control CONTROLS[] = {
	{ 0u, RADIANT_ACT_SHIFTING_FN_HARDER },
	{ 1u, RADIANT_ACT_SHIFTING_FN_EASIER },
};

#define NEVER_MS 0x7FFFFFFF

struct took {
	int64_t joining;        /* the slot is ours, the join begins */
	int64_t ready;
	int64_t root;           /* the pairer is done: the root is here */
};

static bool lever_pair(struct took *t)
{
	uint8_t s[32];
	int64_t t0;

	who = &LEVER;
	lever_len = 0u;
	t->joining = t->ready = t->root = NEVER_MS;
	zassert_ok(radiant_act_open_window(&comp.core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	scalar(s);
	rm_link_init(&l, &RM_IO, CONTROLS, ARRAY_SIZE(CONTROLS), 1u, 0xC0FFEE01u, NULL);
	zassert_ok(rm_link_pair(&l, now, RADIANT_ACT_WINDOW_REMOTE, 0u, s,
				comp.core.device_type, 8190u));
	zassert_true(rm_link_candidate(&l, now, DEVNUM));
	t0 = now;
	while (now - t0 < 60000 && l.state != RM_FAILED &&
	       (l.state != RM_READY || l.pairer_on)) {
		slot();
		if (t->joining == NEVER_MS && l.state >= RM_JOINING && l.state != RM_FAILED) {
			t->joining = now - t0;
		}
		if (t->ready == NEVER_MS && l.state == RM_READY) {
			t->ready = now - t0;
		}
	}
	if (l.state == RM_READY && !l.pairer_on) {
		t->root = now - t0;
	}
	return l.state == RM_READY && !l.pairer_on;
}

struct worst {
	int64_t max;
	int64_t sum;
	uint32_t n;
	uint32_t bad;
};

static void note(struct worst *w, int64_t v, bool ok)
{
	w->n++;
	if (!ok) {
		w->bad++;
		return;
	}
	w->sum += v;
	w->max = MAX(w->max, v);
}

static void say(const char *what, const struct worst *w)
{
	uint32_t good = w->n - w->bad;

	printk("  %s: %u of %u, mean %d ms, worst %d ms\n", what, good, w->n,
	       good ? (int)(w->sum / good) : 0, (int)w->max);
}

ZTEST_SUITE(eq_grid, NULL, NULL, NULL, NULL, NULL);

/* The window and the join, whichever slot the lever hears. */
ZTEST(eq_grid, test_a_lever_pairs_and_joins_at_every_phase)
{
	struct worst keys = { 0 };
	struct worst join = { 0 };

	for (uint32_t ph = 0; ph < 2u * PHASES; ph++) {
		struct took t;

		start(ph % PHASES, ph >= PHASES, false, RADIANT_ACT_SHIFTING_REAR);
		(void)lever_pair(&t);
		note(&keys, t.joining, t.joining != NEVER_MS);
		note(&join, t.ready - t.joining, t.ready != NEVER_MS);
	}
	say("window to slot", &keys);
	say("join", &join);
	zassert_equal(keys.bad, 0u, "%u phases never got the slot", keys.bad);
	zassert_equal(join.bad, 0u, "%u phases never joined", join.bad);
	zassert_true(join.max <= 10000, "worst join %d ms", (int)join.max);
}

/* The same with messages lost: the lever keeps a candidate whose key frames
 * it hears, and its waits cover the late last key frame and page 48. */
ZTEST(eq_grid, test_a_lever_pairs_lossy)
{
	struct worst ready = { 0 };

	for (uint32_t ph = 0; ph < 2u * PHASES; ph++) {
		struct took t;

		start(ph % PHASES, ph >= PHASES, false, RADIANT_ACT_SHIFTING_REAR);
		air.lossy = true;
		air.gap_t = now;
		(void)lever_pair(&t);
		note(&ready, t.ready, t.ready != NEVER_MS);
		zassert_true(air.gap > 2500, "a gap of %d ms", (int)air.gap);
	}
	say("window to joined, lossy", &ready);
	zassert_equal(ready.bad, 0u, "%u phases never joined", ready.bad);
}

/* X_AUTH: the root set (page 60 frames, once the window is over) arrives
 * too, and without the second and third ask. */
ZTEST(eq_grid, test_a_lever_gets_the_broadcast_root_at_every_phase)
{
	struct worst root = { 0 };

	for (uint32_t ph = 0; ph < 2u * PHASES; ph++) {
		struct took t;
		bool ok;

		start(ph % PHASES, ph >= PHASES, true, RADIANT_ACT_SHIFTING_REAR);
		ok = lever_pair(&t) && l.pairer.root.have && l.pairer.asks == 0u;
		note(&root, t.root - t.ready, ok);
		if (ok) {
			zassert_mem_equal(l.pairer.root.k_bcast, comp.core.s28.k_bcast, 16);
		}
	}
	say("root after the join", &root);
	zassert_equal(root.bad, 0u, "%u phases without the root", root.bad);
}

/* A tap: one shift, and its answer reaches the lever. It is paired by a
 * channel that hears every slot, so this is the press alone. */
static void presses(bool every_slot, int64_t limit_ms, const char *what)
{
	struct worst w = { 0 };
	struct worst paired = { 0 };

	for (uint32_t ph = 0; ph < 2u * PHASES; ph++) {
		struct took t;

		start(ph % PHASES, ph >= PHASES, false, RADIANT_ACT_SHIFTING_REAR);
		air.every_slot = true;
		zassert_true(lever_pair(&t));
		note(&paired, t.ready, true);
		air.every_slot = every_slot;
		run_ms(3000 + 37 * ph);
		for (int i = 0; i < 4; i++) {
			uint8_t gear = comp.gc.gear;
			uint8_t to = (i & 1) == 0 ? gear + 1u : gear - 1u;
			uint32_t results = l.n.results;
			uint32_t asks = l.n.session_asks;
			int64_t t0 = now;
			int64_t t1 = 0;
			bool ok;

			zassert_ok(rm_link_input(&l, now, i & 1, true));
			/* a tap: up again after 60 ms, answered or not */
			while (now - t0 < 5000 && (l.n.results == results || l.down[i & 1])) {
				if (now - t0 >= 60) {
					zassert_ok(rm_link_input(&l, now, i & 1, false));
				}
				slot();
				if (l.n.results != results && t1 == 0) {
					t1 = now;
				}
			}
			ok = t1 != 0;
			note(&w, t1 - t0, ok);
			run_ms(3000);
			if (ok) {
				zassert_equal(l.last_state, RADIANT_ACT_COMPLETED, "state %u/%u",
					      l.last_state, l.last_reason);
			}
			zassert_equal(comp.gc.gear, to, "phase %u: gear %u, one press is one shift",
				      ph, comp.gc.gear);
			if (every_slot) {
				zassert_equal(l.n.session_asks, asks, "answered: no page 70");
			}
		}
	}
	say("window to joined, 273 counts", &paired);
	say(what, &w);
	zassert_equal(w.bad, 0u, "%u presses unanswered", w.bad);
	zassert_true(w.max <= limit_ms, "worst answer %d ms", (int)w.max);
}

ZTEST(eq_grid, test_a_press_is_answered_at_every_phase)
{
	presses(false, 2000, "press to answer, 8190 counts");
}

/* The remote's own channel: at the awake rate while it presses. */
ZTEST(eq_grid, test_a_press_from_a_channel_at_the_awake_rate)
{
	presses(true, 100, "press to answer, 273 counts");
}

/* ── The rear groups with the front: eq_gpair over this air ─────────────── */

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
};

static void groups(bool lossy)
{
	struct worst w = { 0 };

	who = &REAR;
	for (uint32_t ph = 0; ph < 2u * PHASES; ph++) {
		struct eq_gpair_old res;
		uint8_t s[32];
		int64_t t0;

		start(ph % PHASES, ph >= PHASES, false, RADIANT_ACT_SHIFTING_FRONT);
		air.lossy = lossy;
		air.gap_t = now;
		zassert_ok(radiant_act_open_window(&comp.core, now, RADIANT_ACT_WINDOW_APP,
						   RADIANT_ACT_LOCAL));
		scalar(s);
		memset(&gp, 0, sizeof(gp));
		zassert_ok(eq_gpair_start(&gp, now, s, RADIANT_ACT_STATIONARY, NULL, NULL,
					  NULL));
		t0 = now;
		while (now - t0 < EQ_GPAIR_ACTION_MS + 5000 && eq_gpair_active(&gp)) {
			slot();
		}
		note(&w, now - t0, gp.state == EQ_GPAIR_GROUPED);
		if (gp.state == EQ_GPAIR_GROUPED) {
			zassert_true(eq_gpair_result(&gp, &res));
			zassert_equal(comp.core.slots[res.slot].role,
				      RADIANT_ACT_ROLE_COORDINATOR);
			zassert_false(comp.core.slots[res.slot].pending);
		}
		eq_gpair_wipe(&gp);
	}
	say(lossy ? "button to grouped, lossy" : "button to grouped", &w);
	zassert_equal(w.bad, 0u, "%u phases not grouped", w.bad);
	zassert_true(w.max < EQ_GPAIR_ACTION_MS, "worst %d ms", (int)w.max);
}

ZTEST(eq_grid, test_a_rear_groups_with_a_front_at_every_phase)
{
	groups(false);
}

/* Bench, 2026-12-22: a frame 0 gap past 2.5 s had the rear leave the front
 * whose window it wanted, for the rest of its 30 s. */
ZTEST(eq_grid, test_a_rear_groups_lossy)
{
	groups(true);
}

/* ── No page 60 frame outlives what it says ─────────────────────────────── */

static void deaf_hear(const uint8_t *data, size_t len)
{
	(void)data;
	(void)len;
}

static uint8_t deaf_take(uint8_t out[24])
{
	(void)out;
	return 0u;
}

static void deaf_sent(bool ok)
{
	(void)ok;
}

static void deaf_tick(void)
{
}

static const struct listener DEAF = {
	.hear = deaf_hear, .take = deaf_take, .sent = deaf_sent, .tick = deaf_tick,
};

/* A window closed by hand at every slot of a step, one that ran out, and
 * one that paired: the next slot loaded is no longer its page 60. */
ZTEST(eq_grid, test_no_page_60_after_its_window)
{
	for (uint32_t ph = 0; ph < 4u * PHASES; ph++) {
		start(0u, false, false, RADIANT_ACT_SHIFTING_REAR);
		who = &DEAF;
		zassert_ok(radiant_act_open_window(&comp.core, now, RADIANT_ACT_WINDOW_REMOTE,
						   RADIANT_ACT_LOCAL));
		for (uint32_t i = 0; i < 200u + ph; i++) {
			slot();
		}
		comp.core.window_until = now; /* its 60 s are over */
		for (uint32_t i = 0; i < 400u; i++) {
			slot();
		}
		zassert_equal(air.stale60, 0u, "%u after a close at slot %u", air.stale60, ph);
	}
	start(0u, false, false, RADIANT_ACT_SHIFTING_REAR);
	zassert_ok(radiant_act_open_window(&comp.core, now, RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	run_ms(70000);
	zassert_equal(comp.core.s28.win, RADIANT_ACT_WIN_NONE);
	zassert_equal(air.stale60, 0u, "%u after it ran out", air.stale60);
	for (uint32_t ph = 0; ph < PHASES; ph++) {
		struct took t;

		start(ph, false, false, RADIANT_ACT_SHIFTING_REAR);
		air.every_slot = true;
		zassert_true(lever_pair(&t));
		run_ms(1000);
		zassert_equal(air.stale60, 0u, "%u after a pairing", air.stale60);
	}
}

/* The gear changer after a battery change: the slots as they are stored, a
 * new session. */
static void comp_restart(void)
{
	const struct radiant_act_slot was = comp.core.slots[l.p.slot];
	struct radiant_act_slot *s = &comp.core.slots[l.p.slot];
	uint32_t k = air.k;
	uint32_t phase = air.phase;
	bool late_host = air.late_host;

	component_start(false, RADIANT_ACT_SHIFTING_REAR);
	air.k = k;
	air.phase = phase;
	air.late_host = late_host;
	air.every_slot = true;
	s->used = true;
	s->role = was.role;
	s->transport = was.transport;
	s->has_key = true;
	memcpy(s->k_slot, was.k_slot, sizeof(s->k_slot));
	s->key_id = was.key_id;
	memcpy(s->desc, was.desc, sizeof(s->desc));
	s->desc_have = was.desc_have;
	s->has_desc_rev = was.has_desc_rev;
	s->desc_rev = was.desc_rev;
	zassert_ok(radiant_act_k_sess(s->k_slot, comp.core.session_id, DEVNUM, &s->k_sess));
}

static void tap(uint8_t control)
{
	zassert_ok(rm_link_input(&l, now, control, true));
	run_ms(60);
	zassert_ok(rm_link_input(&l, now, control, false));
}

/* The wait for the answer (400 ms), then page 48: awake it may have to let the
 * step of another page end (250 ms); in standby the press and the ask each
 * wait for a beacon too.
 * The bench fault of 2026-12-23: a lever (its channel at 273 counts) after a
 * cold restart of the gear changer, whose first page 48 it did not hear. The
 * first press is lost and gets the new session, the second shifts, once. */
static void cold(bool standby, int64_t limit_ms, const char *what)
{
	struct worst w = { 0 };

	for (uint32_t ph = 0; ph < 2u * PHASES; ph++) {
		struct took t;
		uint32_t asks;
		uint8_t gear;
		int64_t t0;

		start(ph % PHASES, ph >= PHASES, false, RADIANT_ACT_SHIFTING_REAR);
		air.every_slot = true;
		zassert_true(lever_pair(&t));
		run_ms(1000);
		comp_restart();
		who = &DEAF;            /* the lever's channel is closed */
		run_ms(3000 + 37 * ph);
		if (standby) {
			run_ms(RADIANT_ACT_POWER_ON_AWAKE_MS); /* no command: standby */
		}
		zassert_equal(radiant_act_standby(&comp.core), standby);
		zassert_not_equal(l.ctl.session_id, comp.core.session_id);
		who = &LEVER;
		air.no48 = true;
		gear = comp.gc.gear;
		asks = l.n.session_asks;
		t0 = now;
		tap(0u);
		while (now - t0 < 5000 && l.ctl.session_id != comp.core.session_id) {
			zassert_true(rm_link_busy(&l), "the channel stays open");
			slot();
		}
		note(&w, now - t0, l.ctl.session_id == comp.core.session_id);
		zassert_equal(l.n.session_asks, asks + 1u);
		run_ms(1000);
		zassert_equal(comp.gc.gear, gear, "the lost press never shifts");
		zassert_false(l.rejoin, "Request Control answered");
		tap(0u);
		run_ms(3000);
		zassert_equal(comp.gc.gear, gear + 1u, "phase %u: gear %u", ph, comp.gc.gear);
		zassert_equal(l.n.session_asks, asks + 1u);
	}
	say(what, &w);
	zassert_equal(w.bad, 0u, "%u levers stay dead", w.bad);
	zassert_true(w.max <= limit_ms, "worst %d ms", (int)w.max);
}

ZTEST(eq_grid, test_a_press_after_a_cold_restart_awake)
{
	cold(false, 750, "press to new session, awake");
}

ZTEST(eq_grid, test_a_press_after_a_cold_restart_standby)
{
	cold(true, 1600, "press to new session, standby");
}
