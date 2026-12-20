/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/equipment/tests/fwd - grouping by buttons (src/eq_gpair.c,
 * CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR; owner ruling 20): the front opens
 * its app window, the rear pairs as a controller, confirms the slot with
 * Request Control, replaces its old grouping and makes the slot its
 * coordinator slot; then the forwarding link of src/eq_fwd.c runs on the
 * result. The air is the front's channel as the rear's search channel
 * hears it: every slot of the awake grid, the rear's frame or burst in the
 * reply slot after it.
 *
 * Provenance: this project's own specification (docs/radiant-shifting.md
 * 3.6.1 and 4; docs/radiant-actuator.md 8, 12.9 and 28.1). No ANT+ document
 * was read for it.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_controller.h>
#include <radiant/radiant_act_core.h>
#include <radiant/radiant_act_shifting.h>
#include <radiant/radiant_profile_actuator.h>

#include "eq_fwd.h"
#include "eq_gpair.h"

#define SLOT_MS   8            /* the awake grid's slot, about 120 Hz */
/* The rear's search channel runs at the awake slot (273 counts). Page 60
 * is held over a 30-slot step as page 1 is (radiant_act_radiant_slot, since
 * 2026-12-19), so an 8190-count search would meet every frame too. */
#define HEAR_MS   SLOT_MS
#define FRONT_A   4242u
#define FRONT_B   4343u
#define REAR_DN   1717u

struct side {
	struct radiant_act_core core;
	struct radiant_act_shifting gc;
	struct radiant_act_shifting_config sc;
	struct radiant_act_config cfg;
	uint32_t rng;
	uint16_t devnum;
};

static struct side rear;
static struct side fa;          /* the front on this bike */
static struct side fb;          /* another gear changer nearby */
static struct eq_gpair gp;
static struct eq_gpair gp2;     /* a second rear answering the same window */
static struct eq_fwd_primary pri;
static struct eq_fwd_member mem;
static int64_t now;
static uint16_t seen;
static uint8_t mem_slot = 0xFF;
static uint32_t scalar_n;
/* Each pairer's search channel: the last message it heard of each front. */
static int64_t heard_t[2][2];

static uint32_t rnd(void *user, uint8_t bits)
{
	struct side *s = user;

	s->rng ^= s->rng << 13;
	s->rng ^= s->rng >> 17;
	s->rng ^= s->rng << 5;
	return bits >= 32 ? s->rng : (s->rng & ((1u << bits) - 1u));
}

static const struct radiant_act_io REAR_IO = { .user = &rear, .random = rnd };
static const struct radiant_act_io FA_IO = { .user = &fa, .random = rnd };
static const struct radiant_act_io FB_IO = { .user = &fb, .random = rnd };

static void side_start(struct side *s, const struct radiant_act_io *io,
		       uint16_t devnum, uint32_t rng)
{
	s->rng = rng;
	s->devnum = devnum;
	zassert_ok(radiant_act_shifting_init(&s->gc, &s->sc));
	radiant_act_config_defaults(&s->cfg, RADIANT_ACT_KIND_GEAR_CHANGER);
	radiant_act_shifting_configure(&s->sc, &s->cfg);
	s->cfg.devnum = devnum;
	s->cfg.has_radiant = true;
	zassert_ok(radiant_act_core_init(&s->core, &s->cfg,
					 &radiant_act_shifting_ops, &s->gc, io,
					 now));
	radiant_act_shifting_start(&s->core);
}

static void front_start(struct side *s, const struct radiant_act_io *io,
			uint16_t devnum, uint32_t rng)
{
	memset(s, 0, sizeof(*s));
	radiant_act_shifting_config_defaults(&s->sc);
	s->sc.type = RADIANT_ACT_SHIFTING_FRONT;
	s->sc.max_gears = 2;
	s->sc.gear_count = 2;
	s->sc.gear = 0;
	s->sc.trim_steps = 3;
	s->sc.accepts_routed = true;
	side_start(s, io, devnum, rng);
}

static void before(void *f)
{
	(void)f;
	now = 1000;
	seen = 0;
	mem_slot = 0xFF;
	memset(&gp, 0, sizeof(gp));
	memset(&gp2, 0, sizeof(gp2));
	memset(heard_t, 0, sizeof(heard_t));
	memset(&rear, 0, sizeof(rear));
	radiant_act_shifting_config_defaults(&rear.sc);
	rear.sc.type = RADIANT_ACT_SHIFTING_REAR;
	rear.sc.gear_count = 12;
	rear.sc.gear = 4;
	rear.sc.primary = true;
	rear.sc.max_per_command = 3;
	side_start(&rear, &REAR_IO, REAR_DN, 0x2468ACE1u);
	front_start(&fa, &FA_IO, FRONT_A, 0x13579BDFu);
	front_start(&fb, &FB_IO, FRONT_B, 0x0F1E2D3Cu);
}

static void scalar(uint8_t out[32])
{
	scalar_n++;
	for (int i = 0; i < 32; i++) {
		out[i] = (uint8_t)(0x40u + i * 7u + scalar_n * 13u);
	}
}

/* The rear's button: confirm stationary (12.9), then the pairer. */
static int rear_button(struct eq_gpair *g, const struct eq_gpair_old *old)
{
	uint8_t s[32];

	scalar(s);
	radiant_act_confirm_stationary(&rear.core, now);
	return eq_gpair_start(g, now, s, radiant_act_activity(&rear.core), old,
			      NULL, NULL);
}

static bool excluded(const struct eq_gpair *g, uint16_t devnum)
{
	const uint16_t *list;
	uint8_t n = eq_gpair_excluded(g, &list);

	for (uint8_t i = 0; i < n; i++) {
		if (list[i] == devnum) {
			return true;
		}
	}
	return false;
}

/* A front's message, heard by pairer `g` (index `gi`) when its search is
 * on that front: it acquires `f` when it is searching and `f` is not left
 * out, hears its messages and answers in the reply slot. */
static void hear(struct side *f, int fi, const struct radiant_act_tx *tx,
		 struct eq_gpair *g, int gi)
{
	uint8_t buf[16];
	uint8_t out[24];
	uint8_t len;

	if (!eq_gpair_active(g) || tx->npackets == 0u ||
	    now - heard_t[gi][fi] < HEAR_MS) {
		return;
	}
	if (eq_gpair_searching(g)) {
		if (excluded(g, f->devnum) ||
		    !eq_gpair_candidate(g, now, f->devnum)) {
			return;
		}
	} else if (!g->pairer.have_devnum || g->pairer.devnum != f->devnum) {
		return;
	}
	heard_t[gi][fi] = now;
	memcpy(buf, tx->packets[0], 8);
	if (tx->npackets == 2u) {
		memcpy(&buf[8], tx->packets[1], 8);
	}
	eq_gpair_hear(g, now, f->devnum, buf, 8u * tx->npackets);
	len = eq_gpair_take(g, now, out);
	if (len != 0u) {
		(void)radiant_act_radiant_receive(&f->core, now, out, len);
		eq_gpair_sent(g, now, true);
	}
}

/* One slot of a front's channel, to both pairers. */
static void front_slot(struct side *f, int fi)
{
	struct radiant_act_tx tx;

	radiant_act_advance(&f->core, now);
	radiant_act_radiant_slot(&f->core, now, &tx);
	hear(f, fi, &tx, &gp, 0);
	hear(f, fi, &tx, &gp2, 1);
}

/* `ms` of the air: front B (when `with_b`, first) and front A beacon. */
static void air(int64_t ms, bool with_b)
{
	int64_t end = now + ms;

	while (now < end) {
		now += SLOT_MS;
		radiant_act_advance(&rear.core, now);
		if (with_b) {
			front_slot(&fb, 1);
		}
		front_slot(&fa, 0);
		(void)eq_gpair_tick(&gp, now);
		(void)eq_gpair_tick(&gp2, now);
	}
}

static void until_done(int64_t max_ms, bool with_b)
{
	for (int64_t t = 0; t < max_ms && eq_gpair_active(&gp); t += 100) {
		air(100, with_b);
	}
}

static const struct radiant_act_slot *slot_at(const struct side *s,
					      uint8_t index)
{
	return index < s->core.cfg.table_size && s->core.slots[index].used
		       ? &s->core.slots[index]
		       : NULL;
}

/* Group with front A from an open app window; the result in `res`. */
static void group(struct eq_gpair_old *res, const struct eq_gpair_old *old)
{
	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, old));
	until_done(40000, false);
	zassert_equal(gp.state, EQ_GPAIR_GROUPED, "state %s",
		      eq_gpair_state_name(gp.state));
	zassert_true(eq_gpair_result(&gp, res));
	eq_gpair_wipe(&gp);
	zassert_equal(res->devnum, FRONT_A);
}

ZTEST_SUITE(eq_gpair, NULL, NULL, before, NULL, NULL);

/* The flow: the front's app window, the rear's button, a *configuration
 * app* slot confirmed by Request Control, then Set Role makes it the
 * coordinator slot. The front follows it, and the app room is free again. */
ZTEST(eq_gpair, test_button_grouping_makes_a_coordinator_slot)
{
	struct eq_gpair_old res;
	const struct radiant_act_slot *s;

	group(&res, NULL);
	s = slot_at(&fa, res.slot);
	zassert_not_null(s);
	zassert_equal(s->role, RADIANT_ACT_ROLE_COORDINATOR);
	zassert_false(s->pending, "Request Control confirmed it");
	zassert_true(s->has_key);
	zassert_equal(memcmp(s->k_slot, res.key, 16), 0, "one K_slot");
	zassert_true(res.end > 1u, "the counters used are behind the end");
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
	zassert_true(radiant_act_room_for(&fa.core, RADIANT_ACT_ROLE_CONFIG_APP) >= 1u,
		     "an app can still pair");
	zassert_equal(eq_gpair_follow(&seen, &fa.core, 0xFF), res.slot);
}

/* The grouping is what `eq gear member` stores: the forwarding link runs on
 * it, and a front press at the rear shifts the front. */
ZTEST(eq_gpair, test_forwarding_runs_on_the_grouping)
{
	static const uint8_t addr[6] = { 1, 2, 3, 4, 5, 0xC0 };
	uint8_t request[] = { 0x00, 0xFF, 90, 0 };
	struct eq_gpair_old res;
	struct radiant_act_proc *p;
	uint8_t b[7];
	size_t len;
	uint8_t cp = 0;
	int lever;

	group(&res, NULL);
	mem_slot = eq_gpair_follow(&seen, &fa.core, mem_slot);
	radiant_act_shifting_set_primary_slot(&fa.core, mem_slot);
	eq_fwd_member_init(&mem, mem_slot);
	eq_fwd_primary_init(&pri, res.key, res.slot, res.devnum, res.end, NULL,
			    NULL);
	zassert_ok(radiant_act_shifting_attach_member(
		&rear.core, 1, RADIANT_ACT_SHIFTING_FRONT, true, &eq_fwd_link,
		&pri));
	zassert_ok(radiant_act_open_window(&rear.core, now,
					   RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	lever = radiant_act_ble_pair(&rear.core, now, addr);
	zassert_true(lever >= 0);
	p = radiant_act_ble_command(&rear.core, now, (uint8_t)lever, request,
				    sizeof(request), &cp);
	zassert_not_null(p);
	for (int i = 0; i < 100; i++) {
		uint8_t burst[24];
		uint8_t up[16];
		uint8_t ulen;

		now += SLOT_MS;
		eq_fwd_primary_time(&pri, now);
		radiant_act_advance(&rear.core, now);
		radiant_act_advance(&fa.core, now);
		eq_fwd_member_poll(&mem, &fa.core, now);
		if (eq_fwd_primary_take(&pri, now, burst)) {
			for (uint8_t k = 0; k < 3u; k++) {
				(void)eq_fwd_member_burst(&mem, &fa.core, now, k,
							  k == 2u,
							  &burst[8u * k]);
			}
		}
		if (eq_fwd_member_take(&mem, up, &ulen)) {
			eq_fwd_primary_hear(&pri, now, up, ulen);
			eq_fwd_member_sent(&mem, true);
		}
		if (i == 20) {
			zassert_true(eq_fwd_primary_ready(&pri),
				     "Request Control on the new slot");
			len = radiant_act_shifting_input_body(
				1, 2, RADIANT_ACT_SHIFTING_FN_FRONT_HARDER,
				RADIANT_ACT_ACTION_PRESSED, 1, 0, b);
			p = radiant_act_ble_command(&rear.core, now,
						    (uint8_t)lever, b, len, &cp);
			zassert_not_null(p);
		}
	}
	zassert_equal(p->state, RADIANT_ACT_COMPLETED, "state %u reason %u",
		      p->state, p->reason);
	zassert_equal(fa.gc.gear, 1, "the front moved");
}

/* 12.9: a source that says *active* outranks the button's confirmation, and
 * nothing goes on the air. */
ZTEST(eq_gpair, test_refused_while_riding)
{
	radiant_act_set_sensor(&rear.core, now, 1);
	zassert_equal(rear_button(&gp, NULL), -EBUSY);
	zassert_equal(gp.state, EQ_GPAIR_RIDING);
	zassert_false(eq_gpair_active(&gp));
}

/* A window that ran out (60 s) leaves nothing to match: the candidate is
 * left out after 2.5 s, and the action ends after 30 s with no slot taken. */
ZTEST(eq_gpair, test_window_timed_out)
{
	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	air(61000, false);
	zassert_ok(rear_button(&gp, NULL));
	until_done(40000, false);
	zassert_equal(gp.state, EQ_GPAIR_NO_WINDOW, "state %s",
		      eq_gpair_state_name(gp.state));
	zassert_equal(radiant_act_used_slots(&fa.core), 0);
}

/* A gear changer without a window is acquired first: it is left out of the
 * search after 2.5 s and the front with the window is grouped. */
ZTEST(eq_gpair, test_skips_a_gear_changer_without_a_window)
{
	struct eq_gpair_old res;

	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, NULL));
	air(3000, true);                /* B is the first acquired */
	zassert_true(excluded(&gp, FRONT_B), "B left out");
	until_done(40000, true);
	zassert_equal(gp.state, EQ_GPAIR_GROUPED, "state %s",
		      eq_gpair_state_name(gp.state));
	zassert_true(eq_gpair_result(&gp, &res));
	zassert_equal(res.devnum, FRONT_A);
	zassert_equal(radiant_act_used_slots(&fb.core), 0);
}

/* A remote window is not a grouping window: the rear never answers it. */
ZTEST(eq_gpair, test_remote_window_is_not_taken)
{
	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, NULL));
	until_done(40000, false);
	zassert_equal(gp.state, EQ_GPAIR_NO_WINDOW);
	zassert_equal(radiant_act_used_slots(&fa.core), 0);
}

/* Two rears answer one window within its collection: the front takes
 * neither (28.1.6), and both show *failed*. */
ZTEST(eq_gpair, test_two_rears_in_one_window_both_fail)
{
	uint8_t s[32];

	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, NULL));
	scalar(s);
	zassert_ok(eq_gpair_start(&gp2, now, s, RADIANT_ACT_STATIONARY, NULL,
				  NULL, NULL));
	until_done(40000, false);
	for (int i = 0; i < 400 && eq_gpair_active(&gp2); i++) {
		air(100, false);
	}
	zassert_equal(gp.state, EQ_GPAIR_FAILED, "state %s",
		      eq_gpair_state_name(gp.state));
	zassert_equal(gp2.state, EQ_GPAIR_FAILED, "state %s",
		      eq_gpair_state_name(gp2.state));
	for (uint8_t i = 0; i < fa.core.cfg.table_size; i++) {
		const struct radiant_act_slot *t = slot_at(&fa, i);

		zassert_true(t == NULL || t->role != RADIANT_ACT_ROLE_COORDINATOR);
	}
}

/* A front with room for an app but none left for the room it keeps after a
 * coordinator, and a full one: *table full*. Changed 2026-12-19: room 1 is
 * no longer refused before the keys (the rear asked for room 2). The rear
 * joins, the front refuses Set Role *controllers full* (the room kept, now
 * checked there), and the rear removes its own slot again: the table is as
 * it was. Room 0 is still refused before any key is exchanged. */
ZTEST(eq_gpair, test_table_full)
{
	uint8_t key[16];
	int n = 0;

	for (uint8_t i = 0; i < 16u; i++) {
		memset(key, 0x30 + i, sizeof(key));
		if (radiant_act_pair_radiant(&fa.core, now, key,
					     RADIANT_ACT_ROUTE_APP,
					     RADIANT_ACT_ROLE_RIDER, false) < 0) {
			break;
		}
		n++;
	}
	zassert_true(n > 0);
	zassert_equal(radiant_act_room_for(&fa.core, RADIANT_ACT_ROLE_CONFIG_APP), 1);
	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, NULL));
	until_done(40000, false);
	zassert_equal(gp.state, EQ_GPAIR_TABLE_FULL, "state %s",
		      eq_gpair_state_name(gp.state));
	zassert_equal(radiant_act_used_slots(&fa.core), (uint8_t)n);

	/* the last slot an app's: room 0 on the air, the pairer's own rule */
	memset(key, 0x77, sizeof(key));
	zassert_true(radiant_act_pair_radiant(&fa.core, now, key,
					      RADIANT_ACT_ROUTE_APP,
					      RADIANT_ACT_ROLE_CONFIG_APP,
					      false) >= 0);
	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, NULL));
	until_done(40000, false);
	zassert_equal(gp.state, EQ_GPAIR_TABLE_FULL);
	zassert_equal(radiant_act_used_slots(&fa.core), (uint8_t)(n + 1));
}

/* Room 1 on a front whose app already holds its room (2026-12-19): frame 0
 * cannot say so, and the rear asked for room 2 and refused it. Now the
 * front checks on Set Role, which fits, and the grouping is made. */
ZTEST(eq_gpair, test_room_one_with_the_app_present_groups)
{
	struct eq_gpair_old res;
	uint8_t key[16];
	int n = 0;

	for (uint8_t i = 0; i < 16u &&
	     radiant_act_room_for(&fa.core, RADIANT_ACT_ROLE_CONFIG_APP) > 2u; i++) {
		memset(key, 0x30 + i, sizeof(key));
		zassert_true(radiant_act_pair_radiant(&fa.core, now, key,
						      RADIANT_ACT_ROUTE_APP,
						      RADIANT_ACT_ROLE_RIDER,
						      false) >= 0);
		n++;
	}
	memset(key, 0x77, sizeof(key));
	zassert_true(radiant_act_pair_radiant(&fa.core, now, key,
					      RADIANT_ACT_ROUTE_APP,
					      RADIANT_ACT_ROLE_CONFIG_APP,
					      false) >= 0);
	zassert_equal(radiant_act_room_for(&fa.core, RADIANT_ACT_ROLE_CONFIG_APP), 1);
	group(&res, NULL);
	zassert_equal(slot_at(&fa, res.slot)->role, RADIANT_ACT_ROLE_COORDINATOR);
	zassert_equal(radiant_act_used_slots(&fa.core), (uint8_t)(n + 2));
}

/* Grouping again with the same front replaces the old grouping: the old
 * slot answers its own key, is removed from the new slot, and the front
 * follows the new coordinator slot. */
ZTEST(eq_gpair, test_regroup_replaces_the_old_slot)
{
	struct eq_gpair_old first;
	struct eq_gpair_old second;

	group(&first, NULL);
	mem_slot = eq_gpair_follow(&seen, &fa.core, mem_slot);
	zassert_equal(mem_slot, first.slot);
	air(70000, false);              /* the first window is over */
	group(&second, &first);
	zassert_true(gp.old_removed, "the old slot removed");
	zassert_not_equal(second.slot, first.slot);
	zassert_is_null(slot_at(&fa, first.slot));
	zassert_equal(slot_at(&fa, second.slot)->role,
		      RADIANT_ACT_ROLE_COORDINATOR);
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
	zassert_true(second.end > 1u);
	mem_slot = eq_gpair_follow(&seen, &fa.core, mem_slot);
	zassert_equal(mem_slot, second.slot, "the member follows the new slot");
}

/* An old record whose slot index the front has since given to someone else
 * (here a lever, after a reset of the front): the old key is not answered,
 * so that slot is never removed; the grouping itself goes on. */
ZTEST(eq_gpair, test_regroup_leaves_a_reused_slot_alone)
{
	struct eq_gpair_old stale = { .devnum = FRONT_A, .end = 500 };
	struct eq_gpair_old res;
	uint8_t key[16];
	int lever;

	memset(key, 0x55, sizeof(key));
	memset(stale.key, 0xAA, sizeof(stale.key));
	lever = radiant_act_pair_radiant(&fa.core, now, key,
					 RADIANT_ACT_ROUTE_APP,
					 RADIANT_ACT_ROLE_RIDER, false);
	zassert_true(lever >= 0);
	stale.slot = (uint8_t)lever;
	group(&res, &stale);
	zassert_false(gp.old_removed);
	zassert_not_null(slot_at(&fa, (uint8_t)lever), "the lever stays");
	zassert_equal(slot_at(&fa, (uint8_t)lever)->role, RADIANT_ACT_ROLE_RIDER);
	zassert_equal(slot_at(&fa, res.slot)->role, RADIANT_ACT_ROLE_COORDINATOR);
}

/* The member's side: a coordinator slot new since the last look is the one
 * to follow; one removed falls back to the lowest left, then none. */
ZTEST(eq_gpair, test_follow_takes_the_newest_coordinator)
{
	uint8_t k1[16];
	uint8_t k2[16];
	int a;
	int b;

	memset(k1, 1, sizeof(k1));
	memset(k2, 2, sizeof(k2));
	zassert_equal(eq_gpair_follow(&seen, &fa.core, 0xFF), 0xFF);
	a = radiant_act_pair_radiant(&fa.core, now, k1, RADIANT_ACT_ROUTE_APP,
				     RADIANT_ACT_ROLE_COORDINATOR, false);
	zassert_true(a >= 0);
	zassert_equal(eq_gpair_follow(&seen, &fa.core, 0xFF), a);
	b = radiant_act_pair_radiant(&fa.core, now, k2, RADIANT_ACT_ROUTE_APP,
				     RADIANT_ACT_ROLE_COORDINATOR, false);
	zassert_true(b >= 0);
	zassert_equal(eq_gpair_follow(&seen, &fa.core, (uint8_t)a), b);
	zassert_equal(eq_gpair_follow(&seen, &fa.core, (uint8_t)b), b,
		      "still the newest");
	fa.core.slots[b].used = false;  /* removed */
	zassert_equal(eq_gpair_follow(&seen, &fa.core, (uint8_t)b), a);
	fa.core.slots[a].used = false;
	zassert_equal(eq_gpair_follow(&seen, &fa.core, (uint8_t)a), 0xFF);
}

/* Silence: the rear's clock alone, nothing heard. */
static void quiet(int64_t ms)
{
	for (int64_t end = now + ms; now < end;) {
		now += 100;
		(void)eq_gpair_tick(&gp, now);
	}
}

/* The front goes quiet (out of range, off) while the keys go: the pairer
 * waits for reply slots with no timer of its own, and the action's own
 * deadline ends it. */
ZTEST(eq_gpair, test_front_silent_while_keys_go_fails)
{
	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, NULL));
	for (int i = 0; i < 400 && gp.pairer.state != RADIANT_ACT_PAIRER_SENDING;
	     i++) {
		air(SLOT_MS, false);
	}
	zassert_equal(gp.pairer.state, RADIANT_ACT_PAIRER_SENDING);
	quiet(EQ_GPAIR_ACTION_MS);
	zassert_equal(gp.state, EQ_GPAIR_FAILED, "state %s",
		      eq_gpair_state_name(gp.state));
	zassert_false(eq_gpair_active(&gp));
}

/* The front goes quiet after a step of the join went: the step is given
 * up by time, not only by tries (no message, no reply slot, no try). */
ZTEST(eq_gpair, test_front_silent_while_joining_fails)
{
	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, NULL));
	for (int i = 0; i < 100000 && !(gp.state == EQ_GPAIR_JOINING &&
					 gp.step_out); i++) {
		air(SLOT_MS, false);
	}
	zassert_equal(gp.state, EQ_GPAIR_JOINING);
	quiet((int64_t)EQ_GPAIR_STEP_TRIES * EQ_GPAIR_STEP_RETRY_MS + 200);
	zassert_equal(gp.state, EQ_GPAIR_FAILED, "state %s",
		      eq_gpair_state_name(gp.state));
}

/* â”€â”€ Review findings 04 and 11 (2026-12-19) â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€ */

/* Finding 11: the pairer leaves out up to 8 gear changers, a search
 * channel's exclusion list holds 4. The radio is given the 4 most recent;
 * an older one the radio can still find is refused as a candidate, and the
 * front with the window is grouped after a fifth non-matching one. */
ZTEST(eq_gpair, test_fifth_skipped_candidate_then_the_front)
{
	struct eq_gpair_old res;
	const uint16_t *list;
	uint8_t n;

	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, NULL));
	for (uint16_t dn = 5001u; dn <= 5005u; dn++) {
		zassert_true(eq_gpair_candidate(&gp, now, dn));
		now += RADIANT_ACT_PAIRER_CANDIDATE_WAIT_MS;
		(void)eq_gpair_tick(&gp, now);
		zassert_true(eq_gpair_searching(&gp), "%u left out", dn);
	}
	zassert_equal(eq_gpair_excluded(&gp, &list), 5u);
	n = eq_gpair_excluded_radio(&gp, &list);
	zassert_equal(n, EQ_ID_LIST_MAX, "never past the radio's list");
	for (uint8_t i = 0; i < n; i++) {
		zassert_equal(list[i], (uint16_t)(5002u + i), "the most recent");
	}
	/* the oldest, found again by the radio: refused in software */
	zassert_false(eq_gpair_candidate(&gp, now, 5001u));
	zassert_true(eq_gpair_searching(&gp));
	until_done(40000, false);
	zassert_equal(gp.state, EQ_GPAIR_GROUPED, "state %s",
		      eq_gpair_state_name(gp.state));
	zassert_true(eq_gpair_result(&gp, &res));
	zassert_equal(res.devnum, FRONT_A);
}

/* The primary's link to the member for `slots` slots (as in
 * test_forwarding_runs_on_the_grouping). */
static void link_run(int slots)
{
	for (int i = 0; i < slots; i++) {
		uint8_t burst[24];
		uint8_t up[16];
		uint8_t ulen;

		now += SLOT_MS;
		eq_fwd_primary_time(&pri, now);
		radiant_act_advance(&rear.core, now);
		radiant_act_advance(&fa.core, now);
		eq_fwd_member_poll(&mem, &fa.core, now);
		if (eq_fwd_primary_take(&pri, now, burst)) {
			for (uint8_t k = 0; k < 3u; k++) {
				(void)eq_fwd_member_burst(&mem, &fa.core, now, k,
							  k == 2u,
							  &burst[8u * k]);
			}
		}
		if (eq_fwd_member_take(&mem, up, &ulen)) {
			eq_fwd_primary_hear(&pri, now, up, ulen);
			eq_fwd_member_sent(&mem, true);
		}
	}
}

/* A regrouping with the same front whose Set Role ran at the front with
 * its answer lost, after the old slot was removed. */
static void regroup_set_role_lost(struct eq_gpair_old *first)
{
	group(first, NULL);
	mem_slot = eq_gpair_follow(&seen, &fa.core, mem_slot);
	air(70000, false);              /* the first window is over */
	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, first));
	for (int i = 0; i < 100000; i++) {
		const struct radiant_act_slot *s;

		air(SLOT_MS, false);
		s = gp.ctl_on ? slot_at(&fa, gp.ctl.slot) : NULL;
		if (s != NULL && s->role == RADIANT_ACT_ROLE_COORDINATOR) {
			break;          /* run: the answer is not heard */
		}
		zassert_true(eq_gpair_active(&gp), "state %s",
			     eq_gpair_state_name(gp.state));
	}
	zassert_true(gp.old_removed, "the old slot went first");
	quiet(EQ_GPAIR_ACTION_MS);
}

/* Finding 04: the answer to Set Role is lost after the old slot was
 * removed. The rear does not discard the new pairing: it keeps it,
 * unconfirmed, and the link confirms the slot's role when the front is
 * back before it forwards anything. */
ZTEST(eq_gpair, test_lost_set_role_answer_is_recovered)
{
	struct eq_gpair_old first;
	struct eq_gpair_old res;

	regroup_set_role_lost(&first);
	zassert_equal(gp.state, EQ_GPAIR_UNCONFIRMED, "state %s",
		      eq_gpair_state_name(gp.state));
	zassert_true(eq_gpair_old_gone(&gp));
	zassert_true(eq_gpair_result(&gp, &res), "the new record is kept");
	eq_gpair_wipe(&gp);
	zassert_not_equal(res.slot, first.slot);
	zassert_is_null(slot_at(&fa, first.slot), "the old slot is gone");
	mem_slot = eq_gpair_follow(&seen, &fa.core, mem_slot);
	zassert_equal(mem_slot, res.slot, "the front follows the new slot");

	radiant_act_shifting_set_primary_slot(&fa.core, mem_slot);
	eq_fwd_member_init(&mem, mem_slot);
	eq_fwd_primary_init(&pri, res.key, res.slot, res.devnum, res.end, NULL,
			    NULL);
	eq_fwd_primary_verify_role(&pri);
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_PENDING);
	for (int i = 0; i < 600 && eq_fwd_primary_verified(&pri) ==
					   EQ_FWD_VERIFY_PENDING; i++) {
		zassert_false(eq_fwd_primary_ready(&pri),
			      "nothing forwarded before it is confirmed");
		link_run(1);
	}
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_OK);
	zassert_true(eq_fwd_primary_ready(&pri));
	zassert_equal(slot_at(&fa, res.slot)->role, RADIANT_ACT_ROLE_COORDINATOR);
}

/* Finding 04, recovery failing: the slot kept does not answer its key
 * while the front is heard (here a record whose key is not the slot's).
 * The link gives up after its tries and says the pairing must be repeated;
 * nothing is forwarded on it. */
ZTEST(eq_gpair, test_unconfirmed_grouping_that_fails_says_so)
{
	struct eq_gpair_old first;
	struct eq_gpair_old res;

	regroup_set_role_lost(&first);
	zassert_equal(gp.state, EQ_GPAIR_UNCONFIRMED);
	zassert_true(eq_gpair_result(&gp, &res));
	eq_gpair_wipe(&gp);
	mem_slot = eq_gpair_follow(&seen, &fa.core, mem_slot);
	radiant_act_shifting_set_primary_slot(&fa.core, mem_slot);
	eq_fwd_member_init(&mem, mem_slot);
	res.key[0] ^= 0x5Au;
	eq_fwd_primary_init(&pri, res.key, res.slot, res.devnum, res.end, NULL,
			    NULL);
	eq_fwd_primary_verify_role(&pri);
	link_run((int)((EQ_FWD_VERIFY_TRIES + 2u) * EQ_FWD_RC_RETRY_MS / SLOT_MS));
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_FAILED);
	zassert_false(eq_fwd_primary_ready(&pri));
}
