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
static struct eq_gpair_follow gf;
static uint8_t mem_slot = 0xFF;
static uint32_t scalar_n;
/* Each pairer's search channel: the last message it heard of each front. */
static int64_t heard_t[2][2];
/* Owner ruling 41: the pairer's Set Role never reaches the front (eq_gpair.c
 * enum step: STEP_SET_ROLE is 3); the link's member is off (the rear's
 * slots run, nothing is heard), or answers the link's own commands busy. */
#define T_STEP_SET_ROLE 3u
static bool lose_set_role;
static bool lose_steps;         /* none of the pairer's commands does */
/* Bits of eq_gpair.c enum step (ruling 100): commands of the step that never
 * reach the front; the front's tagged answers the rear does not hear in it. */
#define T_STEP_RC_NEW      0u
#define T_STEP_RC_OLD      1u
#define T_STEP_LEND_OLD    2u
#define T_STEP_REMOVE_SELF 4u
#define T_STEP_RC_LEFT     6u
#define T_STEP_REMOVE_LEFT 7u
#define T_BIT(step)        (1u << (step))
static uint32_t lost_steps;
static uint32_t deaf_steps;
/* As the radio: a burst is refused in the slot a tagged answer came in, as that is
 * still being acknowledged. */
static bool radio_acks;
static bool front_gone;         /* off the air: neither side hears the other */
static const struct side *off_air; /* the same for this front only */
/* What the rear has in flash ("eq/gleft"): it outlives the pairer's state. */
static struct eq_gpair_old flash_left[EQ_GPAIR_LEFT_MAX];
static uint8_t flash_n;
static bool flash_fails;        /* a store is refused, the flash as it was */
static bool lend_fails;         /* storing that the old slot is lent is refused */
static uint8_t n_lent;
static bool front_off;
static bool front_busy;
static bool gp_link;            /* the clean-up goes over the link */
static bool link_parts;         /* the link's commands go as page 62 (EQUIPMENT_SHIFTING_RELAY) */
static bool lent;               /* a part of the clean-up is with the link */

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
	eq_gpair_follow_init(&gf);
	off_air = NULL;
	mem_slot = 0xFF;
	lose_set_role = false;
	lose_steps = false;
	lost_steps = 0;
	radio_acks = false;
	deaf_steps = 0;
	front_gone = false;
	flash_n = 0;
	flash_fails = false;
	lend_fails = false;
	n_lent = 0;
	memset(flash_left, 0, sizeof(flash_left));
	front_off = false;
	front_busy = false;
	gp_link = false;
	link_parts = false;
	lent = false;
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

static int left_flash(void *user, const struct eq_gpair_old *left, uint8_t n)
{
	(void)user;
	zassert_true(n <= EQ_GPAIR_LEFT_MAX);
	if (flash_fails) {
		return -EIO;
	}
	memset(flash_left, 0, sizeof(flash_left));
	memcpy(flash_left, left, n * sizeof(left[0]));
	flash_n = n;
	return 0;
}

static int lend_flash(void *user)
{
	(void)user;
	n_lent += lend_fails ? 0u : 1u;
	return lend_fails ? -EIO : 0;
}

/* The rear's button: confirm stationary (12.9), then the pairer. */
static int rear_button(struct eq_gpair *g, const struct eq_gpair_old *old)
{
	uint8_t s[32];
	int rc;

	scalar(s);
	radiant_act_confirm_stationary(&rear.core, now);
	rc = eq_gpair_start(g, now, s, radiant_act_activity(&rear.core), old,
			    NULL, NULL);
	if (rc == 0) {
		struct eq_gpair_old left[EQ_GPAIR_LEFT_MAX];

		memcpy(left, flash_left, sizeof(left));
		eq_gpair_leftovers(g, left, flash_n, left_flash, NULL);
		g->lend = lend_flash;
	}
	return rc;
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

	if (!eq_gpair_active(g) || tx->npackets == 0u || front_gone || f == off_air ||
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
	if (tx->npackets != 2u || (deaf_steps & T_BIT(g->step)) == 0u) {
		eq_gpair_hear(g, now, f->devnum, buf, 8u * tx->npackets);
	}
	len = eq_gpair_take(g, now, out);
	if (len == 24u && radio_acks && tx->npackets == 2u) {
		eq_gpair_refused(g, now);
	} else if (len != 0u) {
		bool lost = len == 24u &&
			    (lose_steps || (lost_steps & T_BIT(g->step)) != 0u ||
			     (lose_set_role && g->step == T_STEP_SET_ROLE));

		if (!lost) {
			(void)radiant_act_radiant_receive(&f->core, now, out,
							  len);
		}
		eq_gpair_sent(g, now, !lost);   /* as the radio reports it */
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
		(void)eq_gpair_follow(&gf, &fa.core); /* as the front does at any change */
	}
}

static const struct radiant_act_slot *slot_at(const struct side *s,
					      uint8_t index)
{
	return index < s->core.cfg.table_size && s->core.slots[index].used
		       ? &s->core.slots[index]
		       : NULL;
}

/* The coordinator slot the front follows now. */
static uint8_t follow(void)
{
	(void)eq_gpair_follow(&gf, &fa.core);
	return gf.cur;
}

/* As kind_shifting.c's mem_follow(). */
static void member_follows(void)
{
	mem_slot = follow();
	radiant_act_shifting_set_primary_slot(&fa.core, mem_slot);
	eq_fwd_member_init(&mem, mem_slot);
}

/* The rear keeps no key once an action is over. */
static void no_keys_left(void)
{
	static const uint8_t none[sizeof(gp.left)];
	static const uint8_t zero[32];

	zassert_mem_equal(gp.left, none, sizeof(none));
	zassert_mem_equal(gp.ctl.k_slot, zero, 16);
	zassert_mem_equal(gp.old.k_slot, zero, 16);
	zassert_mem_equal(gp.old_rec.key, zero, 16);
	zassert_mem_equal(gp.pairer.k_slot, zero, 16);
	zassert_mem_equal(gp.pairer.scalar, zero, 32);
}

/* The leftovers at one front go, but not the grouping's slot. */
static void release_at(uint16_t devnum, const struct eq_gpair_old *cur)
{
	struct eq_gpair_old left[EQ_GPAIR_LEFT_MAX];
	int64_t t0 = now;

	memcpy(left, flash_left, sizeof(left));
	(void)eq_gpair_release(&gp, devnum, cur, left, flash_n, left_flash, NULL);
	while (eq_gpair_active(&gp)) {
		zassert_equal(eq_gpair_target(&gp), devnum);
		air(SLOT_MS, true);
		zassert_true(now - t0 <= EQ_GPAIR_AFTER_MS + EQ_GPAIR_OTHER_MS +
						 100);
	}
}

/* What the caller does once it has stored the grouping: only then do the old
 * slots go (kind_shifting.c gp_release(), here on the search channel). Not
 * confirmed: none does. Front B is on the air too. */
static void stored(void)
{
	bool made = gp.state == EQ_GPAIR_GROUPED;
	uint16_t was = gp.old_kept ? gp.old_rec.devnum : 0u;
	struct eq_gpair_old cur;

	zassert_true(eq_gpair_result(&gp, &cur));
	eq_gpair_kept(&gp);
	eq_gpair_wipe(&gp);
	zassert_false(eq_gpair_finished(&gp), "taken");
	if (made) {
		if (was != 0u && was != cur.devnum) {
			release_at(was, &cur);
		}
		release_at(cur.devnum, &cur);
	}
	no_keys_left();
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
	zassert_equal(res->devnum, FRONT_A);
	stored();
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
	zassert_equal(follow(), res.slot);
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
	member_follows();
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

/* A remote window is not a grouping window: the rear never answers it, and
 * leaves it at its first frame 0, not after 2.5 s. */
ZTEST(eq_gpair, test_remote_window_is_not_taken)
{
	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_REMOTE,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, NULL));
	air(1000, false);
	zassert_true(excluded(&gp, FRONT_A), "left at once");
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

/* Grouping again with the same front replaces the old grouping: the front
 * follows the new coordinator slot, and then the old slot answers its own key
 * and removes itself. */
ZTEST(eq_gpair, test_regroup_replaces_the_old_slot)
{
	struct eq_gpair_old first;
	struct eq_gpair_old second;

	group(&first, NULL);
	mem_slot = follow();
	zassert_equal(mem_slot, first.slot);
	air(70000, false);              /* the first window is over */
	group(&second, &first);
	zassert_equal(gp.n_removed, 1u, "the old slot removed");
	zassert_not_equal(second.slot, first.slot);
	zassert_is_null(slot_at(&fa, first.slot));
	zassert_equal(slot_at(&fa, second.slot)->role,
		      RADIANT_ACT_ROLE_COORDINATOR);
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
	zassert_true(second.end > 1u);
	mem_slot = follow();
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
	zassert_false(eq_gpair_old_lent(&gp));
	zassert_not_null(slot_at(&fa, (uint8_t)lever), "the lever stays");
	zassert_equal(slot_at(&fa, (uint8_t)lever)->role, RADIANT_ACT_ROLE_RIDER);
	zassert_equal(slot_at(&fa, res.slot)->role, RADIANT_ACT_ROLE_COORDINATOR);
}

/* A front with two coordinator slots, a then b; the keys are 1 and 2. */
static int coordinator(uint8_t key)
{
	uint8_t k[16];
	int slot;

	memset(k, key, sizeof(k));
	slot = radiant_act_pair_radiant(&fa.core, now, k, RADIANT_ACT_ROUTE_APP,
					RADIANT_ACT_ROLE_COORDINATOR, false);
	zassert_true(slot >= 0);
	return slot;
}

/* The member's side: the newest coordinator slot is the one to follow. While
 * its rear was not heard on it, its removal is a grouping that failed, and the
 * one before it goes on. */
ZTEST(eq_gpair, test_follow_takes_the_newest_coordinator)
{
	int a;
	int b;

	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_SAME);
	zassert_equal(gf.cur, 0xFF);
	a = coordinator(1);
	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_JOINED);
	zassert_equal(gf.cur, a);
	zassert_true(eq_gpair_follow_proven(&gf));
	zassert_false(eq_gpair_follow_proven(&gf), "once");
	b = coordinator(2);
	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_JOINED);
	zassert_equal(gf.cur, b);
	zassert_equal(gf.prev, a);
	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_SAME,
		      "still the newest");
	fa.core.slots[b].used = false;  /* removed */
	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_BACK);
	zassert_equal(gf.cur, a);
	fa.core.slots[a].used = false;
	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_NONE);
	zassert_equal(gf.cur, 0xFF);
}

/* Owner ruling 105: once the new rear was heard, the old one's slot is never
 * followed again, also when the new slot is removed: not at once, and not
 * after a restart (the record is stored). */
ZTEST(eq_gpair, test_follow_never_goes_back_to_an_old_rear)
{
	struct eq_gpair_follow flash;
	int a = coordinator(1);
	int b;

	(void)follow();
	(void)eq_gpair_follow_proven(&gf);
	b = coordinator(2);
	zassert_equal(follow(), b);
	zassert_true(eq_gpair_follow_proven(&gf));
	flash = gf;                     /* the front restarts */
	zassert_equal(eq_gpair_follow(&flash, &fa.core), EQ_GPAIR_F_SAME);
	zassert_equal(flash.cur, b, "not the lowest slot");
	fa.core.slots[b].used = false;
	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_NONE);
	zassert_not_null(slot_at(&fa, (uint8_t)a), "its slot is still there");
	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_SAME);
	zassert_equal(gf.cur, 0xFF);
}

/* A grouping made just before the front restarted, its record not stored: the
 * slot is new to the old record, and followed. And an index given out again
 * under another key is a new grouping, not the old one. */
ZTEST(eq_gpair, test_follow_after_a_restart_and_a_reused_index)
{
	struct eq_gpair_follow flash;
	int a = coordinator(1);
	int b;

	(void)follow();
	(void)eq_gpair_follow_proven(&gf);
	flash = gf;
	b = coordinator(2);
	zassert_equal(eq_gpair_follow(&flash, &fa.core), EQ_GPAIR_F_JOINED);
	zassert_equal(flash.cur, b);
	zassert_equal(flash.prev, a);

	fa.core.slots[a].used = false;
	zassert_equal(follow(), b);
	zassert_equal(gf.prev, 0xFF, "the old slot is gone");
	fa.core.slots[b].used = false;
	zassert_equal(coordinator(3), a, "the lowest free index");
	zassert_equal(coordinator(4), b);
	fa.core.slots[a].used = false;
	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_JOINED);
	zassert_equal(gf.cur, b);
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
	/* the front's key set, each of its frames for a step of 250 ms */
	for (int i = 0; i < RADIANT_ACT_PAIRER_KEYS_WAIT_MS / SLOT_MS &&
			gp.pairer.state != RADIANT_ACT_PAIRER_SENDING;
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
static void join_begins(void)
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
}

ZTEST(eq_gpair, test_front_silent_while_joining_fails)
{
	join_begins();
	quiet((int64_t)EQ_GPAIR_STEP_TRIES * EQ_GPAIR_STEP_RETRY_MS + 200);
	zassert_equal(gp.state, EQ_GPAIR_FAILED, "state %s",
		      eq_gpair_state_name(gp.state));
}

/* The 4 s are the step's, from its first try: the new procedure that a try
 * past 2.52 s is does not start them again. */
ZTEST(eq_gpair, test_a_step_has_4_s_from_its_first_try)
{
	lose_steps = true;
	join_begins();
	air(3300, false);
	zassert_equal(gp.state, EQ_GPAIR_JOINING);
	zassert_true(gp.step_procs >= 2u, "past the 2.52 s of the first");
	quiet(900);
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

/* A burst to the member that answers busy (front_busy): the front's core
 * runs it, and a procedure of the primary's slot is answered *blocked:
 * busy* in place of what the core made of it, as a front in its alignment
 * trim or reference run would (owner rulings 19 and 41). */
static void busy_burst(const uint8_t burst[24])
{
	uint8_t slot = mem.slot;
	struct radiant_act_proc *p = NULL;

	mem.slot = 0xFF;                /* not relayed as the core made it */
	for (uint8_t k = 0; k < 3u; k++) {
		struct radiant_act_proc *r = eq_fwd_member_burst(
			&mem, &fa.core, now, k, k == 2u, &burst[8u * k]);

		if (r != NULL) {
			p = r;
		}
	}
	mem.slot = slot;
	if (p == NULL || p->slot != slot || !p->has_counter) {
		return;
	}
	p->state = RADIANT_ACT_BLOCKED;
	p->reason = RADIANT_ACT_R_BUSY;
	for (size_t i = 0; i < EQ_FWD_TRACK; i++) {
		if (!mem.track[i].used) {
			mem.track[i].used = true;
			mem.track[i].proc = radiant_act_proc_index(&fa.core, p);
			mem.track[i].serial = p->serial;
			mem.track[i].state = 0xFF;
			break;
		}
	}
}

/* The member had a command or not, as kind_shifting.c's mem_decided() and
 * mem_proven(). */
static void member_ran(const struct radiant_act_proc *p)
{
	if (p != NULL && eq_gpair_follow_use(&gf, &fa.core, p->slot)) {
		mem.slot = gf.cur;
		radiant_act_shifting_set_primary_slot(&fa.core, gf.cur);
	}
	if (p != NULL && p->slot == mem.slot && gf.guess != 0u) {
		(void)eq_gpair_follow_proven(&gf);
	}
}

/* A command to the member, as the link in use carries it. */
static struct radiant_act_proc *to_member(const uint8_t cmd[24])
{
	static uint8_t no;
	struct radiant_act_proc *p = NULL;

	mem.guess = (gf.guess & EQ_GPAIR_GUESS_CUR) != 0u;
	no = (no + 1u) & 0x0Fu;
	for (uint8_t k = 0; k < (link_parts ? EQ_FWD_DATA_PARTS : 3u); k++) {
		uint8_t page[8] = { EQ_FWD_PAGE, (uint8_t)(k | (no << 4)) };

		zassert_is_null(p);
		if (link_parts) {
			memcpy(&page[2], &cmd[6u * k], 6);
			p = eq_fwd_member_part(&mem, &fa.core, now, page);
		} else {
			p = eq_fwd_member_burst(&mem, &fa.core, now, k, k == 2u,
						&cmd[8u * k]);
		}
	}
	member_ran(p);
	return p;
}

/* Over the link: the front misses the commands of the clean-up's step. */
static bool step_lost(void)
{
	return (lost_steps & T_BIT(gp.step)) != 0u;
}

/* A slot of the primary's channel with the link in parts (kind_shifting.c
 * eq_kind_page_take()): the clean-up's bursts are lent to it. */
static void parts_slot(void)
{
	uint8_t cmd[24];
	uint8_t page[8];

	if (gp_link && !eq_fwd_primary_lent(&pri, now)) {
		if (lent) {
			eq_gpair_sent(&gp, now, true);
			lent = false;
		}
		if (eq_gpair_take(&gp, now, cmd) == 24u) {
			zassert_true(eq_fwd_primary_lend(&pri, now, cmd));
			lent = true;
		}
	}
	if (eq_fwd_primary_part(&pri, now, page) &&
	    !(gp_link && page[1] >> 4 == pri.lent_no && step_lost())) {
		mem.guess = (gf.guess & EQ_GPAIR_GUESS_CUR) != 0u;
		member_ran(eq_fwd_member_part(&mem, &fa.core, now, page));
	}
}

/* The primary's link to the member for `slots` slots (as in
 * test_forwarding_runs_on_the_grouping). front_off: only the rear's slots
 * run; front_busy: busy_burst(). */
static void link_run(int slots)
{
	for (int i = 0; i < slots; i++) {
		uint8_t burst[24];
		uint8_t up[16];
		uint8_t ulen;

		now += SLOT_MS;
		eq_fwd_primary_time(&pri, now);
		radiant_act_advance(&rear.core, now);
		if (front_off) {
			(void)eq_fwd_primary_take(&pri, now, burst);
			continue;
		}
		radiant_act_advance(&fa.core, now);
		eq_fwd_member_poll(&mem, &fa.core, now);
		if (link_parts) {
			parts_slot();
		} else if (eq_fwd_primary_take(&pri, now, burst)) {
			if (front_busy) {
				busy_burst(burst);
			} else {
				(void)to_member(burst);
			}
		}
		if (eq_fwd_member_take(&mem, up, &ulen)) {
			eq_fwd_primary_hear(&pri, now, up, ulen);
			if (gp_link && (ulen != 16u || (deaf_steps & T_BIT(gp.step)) == 0u)) {
				eq_gpair_hear(&gp, now, FRONT_A, up, ulen);
			}
			eq_fwd_member_sent(&mem, true);
		}
		if (gp_link && !link_parts && eq_fwd_primary_room(&pri, now) &&
		    eq_gpair_take(&gp, now, burst) == 24u) {
			if (!step_lost()) {
				(void)to_member(burst);
			}
			/* another follower of the channel acknowledges it too */
			eq_gpair_sent(&gp, now, true);
		}
		if (gp_link) {
			(void)eq_gpair_tick(&gp, now);
		}
	}
}

/* The slots of the rear's running time `ms` takes (eq_fwd_primary_take()
 * starts the give-up clock at its first slot, then counts each gap). */
#define RUN_SLOTS(ms) ((int)((ms) / SLOT_MS))

/* A regrouping with the same front whose Set Role ran at the front with
 * its answer lost. The old slot is still there (owner ruling 105). */
static void regroup_set_role_lost(struct eq_gpair_old *first)
{
	group(first, NULL);
	mem_slot = follow();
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
	zassert_not_null(slot_at(&fa, first->slot), "the old slot is untouched");
	quiet(EQ_GPAIR_ACTION_MS);
}

/* Finding 04: the answer to Set Role is lost. The rear does not discard the new pairing: it keeps it,
 * unconfirmed, and the link confirms the slot's role when the front is
 * back before it forwards anything. */
ZTEST(eq_gpair, test_lost_set_role_answer_is_recovered)
{
	struct eq_gpair_old first;
	struct eq_gpair_old res;

	regroup_set_role_lost(&first);
	zassert_equal(gp.state, EQ_GPAIR_UNCONFIRMED, "state %s",
		      eq_gpair_state_name(gp.state));
	zassert_false(eq_gpair_old_lent(&gp));
	zassert_equal(eq_gpair_prev_slot(&gp), first.slot, "to go back to");
	zassert_true(eq_gpair_result(&gp, &res), "the new record is kept");
	eq_gpair_wipe(&gp);
	zassert_not_equal(res.slot, first.slot);
	zassert_not_null(slot_at(&fa, first.slot), "until it is confirmed");
	mem_slot = follow();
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

/* The primary's record of an unconfirmed grouping, as kind_shifting.c's
 * gp_apply() makes it: with the session the join knew. */
static void unconfirmed_link(struct eq_gpair_old *res)
{
	uint32_t sid;
	bool controlled;

	zassert_true(eq_gpair_result(&gp, res));
	zassert_true(eq_gpair_session(&gp, &sid, &controlled));
	zassert_equal(sid, fa.core.session_id);
	zassert_true(controlled, "its Request Control completed");
	eq_gpair_kept(&gp);
	eq_gpair_wipe(&gp);
	eq_fwd_primary_init(&pri, res->key, res->slot, res->devnum, res->end,
			    NULL, NULL);
	eq_fwd_primary_verify_role(&pri);
	eq_fwd_primary_session(&pri, sid, controlled);
}

/* Bench 2026-12-23, round 12: Set Role ran, the front followed its new slot and
 * said page 48 at once, to a rear that was still grouping and dropped it. It
 * was never said again, and the rear sent nothing. */
ZTEST(eq_gpair, test_unconfirmed_needs_no_page_48)
{
	struct eq_gpair_old first;
	struct eq_gpair_old res;
	uint8_t up[16];
	uint8_t len;

	regroup_set_role_lost(&first);
	member_follows();
	eq_fwd_member_poll(&mem, &fa.core, now);
	while (eq_fwd_member_take(&mem, up, &len)) {
		eq_fwd_member_sent(&mem, true); /* acknowledged, not kept */
	}
	unconfirmed_link(&res);
	link_run(RUN_SLOTS(1000));
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_OK);
	zassert_true(eq_fwd_primary_ready(&pri));
}

/* Round 4: Set Role never ran, so the front follows the old slot, or none. The
 * rear sends it on the link, the front follows, and answers. */
static void regroup_set_role_never_ran(struct eq_gpair_old *first,
				       struct eq_gpair_old *res);
ZTEST(eq_gpair, test_unconfirmed_set_role_goes_on_the_link)
{
	struct eq_gpair_old first;
	struct eq_gpair_old res;
	uint32_t sid;

	regroup_set_role_never_ran(&first, &res);
	sid = fa.core.session_id;
	eq_fwd_primary_session(&pri, sid, true);
	for (int i = 0; i < RUN_SLOTS(10000) && !eq_fwd_primary_ready(&pri); i++) {
		link_run(1);
		if (follow() != mem.slot) {     /* mem_follow() */
			member_follows();
		}
	}
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_OK);
	zassert_true(eq_fwd_primary_ready(&pri));
	zassert_equal(slot_at(&fa, res.slot)->role, RADIANT_ACT_ROLE_COORDINATOR);
}

/* Bench 2026-12-23, rounds 10 and 14: Set Role ran and its answers were lost
 * until a new procedure went out, 3 s on. That one is *rejected: not permitted*,
 * as the slot has its role: the grouping is made. It was taken for a refusal,
 * and the rear removed the slot the front followed. */
ZTEST(eq_gpair, test_set_role_not_permitted_means_it_ran)
{
	struct eq_gpair_old first;
	struct eq_gpair_old res;
	const struct radiant_act_slot *s = NULL;

	group(&first, NULL);
	air(70000, false);
	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, &first));
	deaf_steps = T_BIT(T_STEP_SET_ROLE);
	for (int i = 0; i < 100000 && (s == NULL || s->role != RADIANT_ACT_ROLE_COORDINATOR);
	     i++) {
		air(SLOT_MS, false);
		s = gp.ctl_on ? slot_at(&fa, gp.ctl.slot) : NULL;
	}
	air(2700, false);               /* past the retransmit limit, 2.52 s */
	deaf_steps = 0;
	until_done(10000, false);
	zassert_equal(gp.state, EQ_GPAIR_GROUPED, "state %s",
		      eq_gpair_state_name(gp.state));
	zassert_true(eq_gpair_result(&gp, &res));
	eq_gpair_wipe(&gp);
	zassert_equal(slot_at(&fa, res.slot)->role, RADIANT_ACT_ROLE_COORDINATOR);
}

/* The same answer to the first Set Role is a refusal, also when it was sent
 * twice: the repeat has the same counter, so it is one procedure, and the
 * answer to both is its own. Here another configuration app gave the slot a
 * role before it. */
ZTEST(eq_gpair, test_set_role_not_permitted_to_a_repeat_is_a_refusal)
{
	struct radiant_act_slot *s = NULL;
	uint8_t tries = 0;
	bool changed = false;

	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, NULL));
	deaf_steps = T_BIT(T_STEP_SET_ROLE);
	for (int i = 0; i < 20000 && eq_gpair_running(&gp); i++) {
		if (!changed && gp.ctl_on && slot_at(&fa, gp.ctl.slot) != NULL &&
		    !slot_at(&fa, gp.ctl.slot)->pending) {
			s = &fa.core.slots[gp.ctl.slot];
			s->role = RADIANT_ACT_ROLE_HEAD_UNIT;
			changed = true;
		}
		if (gp.step == T_STEP_SET_ROLE) {
			tries = MAX(tries, gp.step_tries);
			if (gp.step_tries >= 2u) {
				deaf_steps = 0; /* hears the repeat's answer */
			}
		}
		air(SLOT_MS, false);
	}
	zassert_true(changed);
	zassert_true(tries >= 2u, "sent again (%u)", tries);
	zassert_not_equal(gp.state, EQ_GPAIR_GROUPED, "not our role");
}

/* Set Role is out on the link when the front starts a new session. The new
 * Request Control completes: that is no answer to Set Role, nor is the one to
 * the Request Control before it. Only a Set Role of the new session is. */
ZTEST(eq_gpair, test_set_role_of_the_session_before_is_no_answer)
{
	struct eq_gpair_old first;
	struct eq_gpair_old res;
	int i;

	regroup_set_role_lost(&first);
	member_follows();
	unconfirmed_link(&res);
	pri.rc_done = false;            /* Request Control goes on the link */
	for (i = 0; i < RUN_SLOTS(5000) && !pri.vr_out; i++) {
		link_run(1);
	}
	zassert_true(pri.vr_out, "Set Role is out");
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_PENDING);
	radiant_act_new_session(&fa.core, 0);
	eq_fwd_primary_session(&pri, fa.core.session_id, false);
	for (i = 0; i < RUN_SLOTS(5000) &&
		    (!pri.rc_done || pri.rc_session != fa.core.session_id); i++) {
		link_run(1);
	}
	zassert_true(pri.rc_done && pri.rc_session == fa.core.session_id,
		     "control in the new session");
	front_off = true;               /* no Set Role arrives */
	link_run(RUN_SLOTS(1000));
	front_off = false;
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_PENDING,
		      "confirmed by an answer of the old session");
	link_run(RUN_SLOTS(10000));
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_OK);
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
	member_follows();
	res.key[0] ^= 0x5Au;
	eq_fwd_primary_init(&pri, res.key, res.slot, res.devnum, res.end, NULL,
			    NULL);
	eq_fwd_primary_verify_role(&pri);
	link_run((int)((EQ_FWD_VERIFY_TRIES + 2u) * EQ_FWD_RC_RETRY_MS / SLOT_MS));
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_FAILED);
	zassert_false(eq_fwd_primary_ready(&pri));
}

/* ── Owner ruling 41 (2026-12-19): an unconfirmed grouping gives up ────── */

/* A regrouping with the same front whose Set Role never reached the front,
 * so that the front follows the old slot. `res` the record the rear keeps. */
static void regroup_set_role_never_ran(struct eq_gpair_old *first,
				       struct eq_gpair_old *res)
{
	group(first, NULL);
	mem_slot = follow();
	air(70000, false);              /* the first window is over */
	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, first));
	lose_set_role = true;
	until_done(EQ_GPAIR_ACTION_MS + 10000, false);
	lose_set_role = false;
	zassert_equal(gp.state, EQ_GPAIR_UNCONFIRMED, "state %s",
		      eq_gpair_state_name(gp.state));
	zassert_equal(eq_gpair_prev_slot(&gp), first->slot);
	zassert_true(eq_gpair_result(&gp, res));
	stored();
	zassert_not_null(slot_at(&fa, first->slot));
	zassert_equal(slot_at(&fa, res->slot)->role, RADIANT_ACT_ROLE_CONFIG_APP,
		      "Set Role never ran");
	mem_slot = follow();
	zassert_equal(mem_slot, first->slot, "it follows the old slot");
	member_follows();
	eq_fwd_primary_init(&pri, res->key, res->slot, res->devnum, res->end,
			    NULL, NULL);
	eq_fwd_primary_verify_role(&pri);
}

/* The front is off after that: nothing comes upstream, ever. The rear gives
 * up after EQ_FWD_VERIFY_QUIET_MS of its running time, not one slot
 * before, and says the pairing must be repeated; nothing was forwarded. */
ZTEST(eq_gpair, test_unconfirmed_silent_front_gives_up_at_60_s)
{
	struct eq_gpair_old first;
	struct eq_gpair_old res;

	regroup_set_role_never_ran(&first, &res);
	front_off = true;
	/* the first slot starts the clock: QUIET_MS later is one slot more */
	link_run(RUN_SLOTS(EQ_FWD_VERIFY_QUIET_MS));
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_PENDING);
	zassert_false(eq_fwd_primary_ready(&pri));
	zassert_equal(pri.n.heard, 0u, "the front says nothing");
	link_run(1);
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_FAILED);
	zassert_true(eq_fwd_primary_verify_timed_out(&pri));
	zassert_false(eq_fwd_primary_ready(&pri));
	zassert_equal(pri.n.commands, 0u, "nothing was forwarded");
}

/* A front heard answering the link's Request Control *busy* (rulings 19,
 * 41) is not given up while it does: well past EQ_FWD_VERIFY_QUIET_MS it
 * still waits, and its busy answers cost no try. EQ_FWD_VERIFY_CAP_MS
 * still ends it. */
ZTEST(eq_gpair, test_unconfirmed_busy_front_waits_until_the_cap)
{
	struct eq_gpair_old first;
	struct eq_gpair_old res;

	regroup_set_role_lost(&first);
	zassert_equal(gp.state, EQ_GPAIR_UNCONFIRMED);
	zassert_true(eq_gpair_result(&gp, &res));
	eq_gpair_wipe(&gp);
	member_follows();
	eq_fwd_primary_init(&pri, res.key, res.slot, res.devnum, res.end, NULL,
			    NULL);
	eq_fwd_primary_verify_role(&pri);
	front_busy = true;
	link_run(RUN_SLOTS(2 * EQ_FWD_VERIFY_QUIET_MS));
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_PENDING,
		      "a busy front is waited for");
	zassert_true(pri.n.results > EQ_FWD_VERIFY_TRIES,
		     "it answered busy %u times", pri.n.results);
	zassert_true(pri.vr_tries < EQ_FWD_VERIFY_TRIES, "busy costs no try");
	link_run(RUN_SLOTS(EQ_FWD_VERIFY_CAP_MS - 2 * EQ_FWD_VERIFY_QUIET_MS));
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_PENDING,
		      "not before the cap");
	link_run(1);
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_FAILED,
		      "the cap ends it");
	zassert_true(eq_fwd_primary_verify_timed_out(&pri));
	zassert_false(eq_fwd_primary_ready(&pri));
}

/* A front that relays a page 1 moving or with a request (a trim, a
 * reference run) or a page 2 whose trim changes (its alignment trim) is
 * working: the quiet time starts again. A front heard idle is not: it is
 * given up EQ_FWD_VERIFY_QUIET_MS after its last work. */
ZTEST(eq_gpair, test_unconfirmed_trimming_front_is_not_timed_out)
{
	struct radiant_act_shifting_p1 p1 = {
		.gear = 0, .requested_gear = 0xFF, .gear_count = 2,
		.basis = RADIANT_ACT_BASIS_MEASURED,
	};
	struct radiant_act_shifting_p2 p2 = { .trim = 0 };
	uint8_t page[8];
	uint8_t key[16];
	int8_t prev_trim = 0;
	int last_work = 0;
	int failed_at = -1;

	memset(key, 0x3C, sizeof(key));
	eq_fwd_primary_init(&pri, key, 2, FRONT_A, 1, NULL, NULL);
	eq_fwd_primary_verify_role(&pri);
	front_off = true;               /* only what this test relays */
	for (int s = 0; s < 200 && failed_at < 0; s++) {
		/* a page 1 and 2 a second: 60 s of its reference run, 60 s of
		 * its alignment trim, then idle */
		p1.moving = s < 60;
		p2.trim = (int8_t)(s >= 60 && s < 120 ? (s & 1) : 0);
		if (p1.moving || (s > 0 && p2.trim != prev_trim)) {
			last_work = s;
		}
		prev_trim = p2.trim;
		radiant_act_shifting_p1_encode(&p1, page);
		eq_fwd_primary_hear(&pri, now, page, 8u);
		radiant_act_shifting_p2_encode(&p2, page);
		eq_fwd_primary_hear(&pri, now, page, 8u);
		link_run(RUN_SLOTS(1000));
		if (eq_fwd_primary_verified(&pri) != EQ_FWD_VERIFY_PENDING) {
			failed_at = s;
		}
	}
	zassert_equal(last_work, 120, "the trim back to 0 was the last work");
	zassert_equal(failed_at, last_work + 59,
		      "given up 60 s after its last work, at %d s", failed_at);
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_FAILED,
		      "idle pages are not work");
	zassert_true(eq_fwd_primary_verify_timed_out(&pri));
}

/* Confirmed before EQ_FWD_VERIFY_QUIET_MS: the front was away for 50 s,
 * then confirms; the give-up clock is over and forwarding runs on. */
ZTEST(eq_gpair, test_unconfirmed_confirmed_in_time_cancels_the_timeout)
{
	struct eq_gpair_old first;
	struct eq_gpair_old res;

	regroup_set_role_lost(&first);
	zassert_true(eq_gpair_result(&gp, &res));
	eq_gpair_wipe(&gp);
	member_follows();
	eq_fwd_primary_init(&pri, res.key, res.slot, res.devnum, res.end, NULL,
			    NULL);
	eq_fwd_primary_verify_role(&pri);
	front_off = true;
	link_run(RUN_SLOTS(50000));
	front_off = false;
	for (int i = 0; i < 600 && eq_fwd_primary_verified(&pri) ==
					   EQ_FWD_VERIFY_PENDING; i++) {
		link_run(1);
	}
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_OK);
	link_run(RUN_SLOTS(2 * EQ_FWD_VERIFY_QUIET_MS));
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_OK,
		      "never timed out once confirmed");
	zassert_false(eq_fwd_primary_verify_timed_out(&pri));
	zassert_true(eq_fwd_primary_ready(&pri));
}

/* Restored from "eq/gver" at boot (fwd_start: init, then verify_role): the
 * clock starts at boot, whatever ran before it, and counts only time the
 * rear runs (a gap between two slots counts EQ_FWD_VERIFY_GAP_MS at most). */
ZTEST(eq_gpair, test_unconfirmed_restored_at_boot_starts_the_clock_at_boot)
{
	struct eq_gpair_old first;
	struct eq_gpair_old res;
	int n = 0;

	regroup_set_role_never_ran(&first, &res);
	front_off = true;
	link_run(RUN_SLOTS(40000));     /* before the reboot */
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_PENDING);
	now += 5000;                    /* the reboot */
	eq_fwd_primary_init(&pri, res.key, res.slot, res.devnum, res.end, NULL,
			    NULL);
	eq_fwd_primary_verify_role(&pri);
	link_run(RUN_SLOTS(30000) + 1); /* 30 s since the first slot */
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_PENDING,
		      "70 s since it became unconfirmed, 30 s since boot");
	now += 600000;                  /* the rear stopped for 10 min */
	while (eq_fwd_primary_verified(&pri) == EQ_FWD_VERIFY_PENDING &&
	       n < RUN_SLOTS(60000)) {
		link_run(1);
		n++;
	}
	zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_FAILED);
	zassert_true(eq_fwd_primary_verify_timed_out(&pri));
	/* 30 s, the stop counted as EQ_FWD_VERIFY_GAP_MS, and the rest */
	zassert_equal(n, 1 + RUN_SLOTS(EQ_FWD_VERIFY_QUIET_MS - 30000 -
				       EQ_FWD_VERIFY_GAP_MS),
		      "%d slots", n);
}

/* After it gave up the rear goes back to the old grouping (kind_shifting.c
 * fwd_swap()), which the front never left: that link runs, and the slot of the
 * attempt is a leftover. The next grouping works, and removes both. */
ZTEST(eq_gpair, test_not_confirmed_goes_back_to_the_old_group)
{
	struct eq_gpair_old first;
	struct eq_gpair_old res;
	struct eq_gpair_old old;
	struct eq_gpair_old again;

	regroup_set_role_never_ran(&first, &res);
	zassert_equal(flash_n, 1u, "the old record, to go back to");
	front_off = true;
	link_run(RUN_SLOTS(EQ_FWD_VERIFY_QUIET_MS) + 1);
	zassert_true(eq_fwd_primary_verify_timed_out(&pri));
	res.end = pri.ctl.reserved_end;
	zassert_true(eq_gpair_left_take(flash_left, &flash_n, res.devnum,
					first.slot, &old));
	zassert_mem_equal(old.key, first.key, 16);
	flash_n = eq_gpair_left_put(flash_left, flash_n, &res);
	radiant_act_ctl_destroy(&pri.ctl);
	eq_fwd_primary_init(&pri, old.key, old.slot, old.devnum, old.end, NULL,
			    NULL);
	front_off = false;
	member_follows();
	for (int i = 0; i < 600 && !eq_fwd_primary_ready(&pri); i++) {
		link_run(1);
	}
	zassert_true(eq_fwd_primary_ready(&pri), "the old group works");
	old.end = pri.ctl.reserved_end;
	air(31000, false);              /* configuration is free again */

	group(&again, &old);
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
	zassert_equal(slot_at(&fa, again.slot)->role,
		      RADIANT_ACT_ROLE_COORDINATOR);
	zassert_equal(flash_n, 0u);
	zassert_equal(follow(), again.slot);
}

/* ── Owner ruling 100 (2026-12-22): a failed grouping cleans up ─────────── */

/* One grouping from a fresh window until its result is shown. */
static enum eq_gpair_state attempt(const struct eq_gpair_old *old)
{
	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, old));
	for (int i = 0; i < 20000 && eq_gpair_running(&gp); i++) {
		air(SLOT_MS, false);
	}
	zassert_false(eq_gpair_running(&gp));
	return gp.state;
}

/* The clean-up runs out; the time it took. */
static int64_t clean_done(void)
{
	int64_t t0 = now;

	while (eq_gpair_active(&gp)) {
		air(SLOT_MS, false);
		zassert_true(now - t0 <= EQ_GPAIR_CLEAN_MS + 2 * SLOT_MS,
			     "the rear is quiet for a few seconds at most");
	}
	return now - t0;
}

/* A first grouping fails at each step whose slot the front has confirmed,
 * with the front there: the failure is shown at once, then the slot goes, and
 * nothing is left to do. */
ZTEST(eq_gpair, test_failed_first_grouping_removes_its_slot)
{
	static const struct {
		uint32_t lost, deaf;
		const char *what;
	} c[] = {
		{ 0, T_BIT(T_STEP_RC_NEW), "Request Control answered unheard" },
		{ T_BIT(T_STEP_SET_ROLE), 0, "Set Role never ran" },
		{ 0, T_BIT(T_STEP_SET_ROLE), "Set Role ran, answer lost" },
	};

	for (size_t i = 0; i < ARRAY_SIZE(c); i++) {
		lost_steps = c[i].lost;
		deaf_steps = c[i].deaf;
		zassert_equal(attempt(NULL), EQ_GPAIR_FAILED, "%s", c[i].what);
		zassert_true(gp.cleaning, "%s: shown before the clean-up",
			     c[i].what);
		zassert_equal(radiant_act_used_slots(&fa.core), 1);
		zassert_equal(flash_n, 1u, "%s: stored until it is gone",
			      c[i].what);
		zassert_true(clean_done() < 500, "%s: quick", c[i].what);
		zassert_equal(radiant_act_used_slots(&fa.core), 0, "%s",
			      c[i].what);
		zassert_equal(flash_n, 0u, "%s", c[i].what);
		zassert_equal(gp.state, EQ_GPAIR_FAILED);
		no_keys_left();
		air(70000, false);
	}
}

/* Request Control never reached the front: the slot is pending, its removal
 * is refused, and the front frees it itself. Nothing is stored. */
ZTEST(eq_gpair, test_failed_grouping_with_a_pending_slot)
{
	lost_steps = T_BIT(T_STEP_RC_NEW);
	zassert_equal(attempt(NULL), EQ_GPAIR_FAILED);
	(void)clean_done();
	zassert_equal(flash_n, 0u);
	air(RADIANT_ACT_PAIR_PENDING_MS, false);
	zassert_equal(radiant_act_used_slots(&fa.core), 0);
}

/* A regrouping that fails with the new slot confirmed at the front: the new
 * slot goes, the old grouping is as it was, and the front follows it. */
ZTEST(eq_gpair, test_failed_regrouping_keeps_the_old_one)
{
	static const uint32_t deaf[] = {
		T_BIT(T_STEP_RC_NEW),
	};
	struct eq_gpair_old first;

	group(&first, NULL);
	mem_slot = follow();
	for (size_t i = 0; i < ARRAY_SIZE(deaf); i++) {
		air(70000, false);
		deaf_steps = deaf[i];
		zassert_equal(attempt(&first), EQ_GPAIR_FAILED);
		zassert_false(eq_gpair_old_lent(&gp));
		(void)clean_done();
		first.end += 128u;      /* the counters its steps took */
		zassert_equal(radiant_act_used_slots(&fa.core), 1, "case %u",
			      (unsigned int)i);
		zassert_not_null(slot_at(&fa, first.slot));
		mem_slot = follow();
		zassert_equal(mem_slot, first.slot, "the front follows the old");
		zassert_equal(flash_n, 0u);
	}
	radiant_act_shifting_set_primary_slot(&fa.core, mem_slot);
	eq_fwd_member_init(&mem, mem_slot);
	eq_fwd_primary_init(&pri, first.key, first.slot, first.devnum, first.end,
			    NULL, NULL);
	link_run(100);
	zassert_true(eq_fwd_primary_ready(&pri), "the old link runs");
}

/* `eq gear pair stop` in the join is a failure like any other. */
ZTEST(eq_gpair, test_stopped_grouping_removes_its_slot)
{
	join_begins();
	eq_gpair_cancel(&gp);
	zassert_equal(gp.state, EQ_GPAIR_FAILED);
	zassert_true(eq_gpair_active(&gp));
	(void)clean_done();
	air(RADIANT_ACT_PAIR_PENDING_MS, false);
	zassert_equal(radiant_act_used_slots(&fa.core), 0);
	zassert_equal(flash_n, 0u);
}

/* A stop that comes after the grouping is made and before the caller took it:
 * the front follows the new slot, so the result stays. Once it is taken a stop has nothing to do. */
ZTEST(eq_gpair, test_stop_after_the_end_keeps_the_grouping)
{
	struct eq_gpair_old first;
	struct eq_gpair_old res;

	for (int lost = 0; lost < 2; lost++) {
		before(NULL);
		group(&first, NULL);
		zassert_false(eq_gpair_finished(&gp), "taken");
		air(70000, false);      /* the last window is over */
		lose_set_role = lost != 0;
		(void)attempt(&first);
		zassert_equal(gp.state, lost != 0 ? EQ_GPAIR_UNCONFIRMED
						  : EQ_GPAIR_GROUPED);
		zassert_false(eq_gpair_old_lent(&gp));
		zassert_true(eq_gpair_finished(&gp));
		eq_gpair_cancel(&gp);
		zassert_true(eq_gpair_finished(&gp));
		zassert_true(eq_gpair_result(&gp, &res), "thrown away");
		zassert_not_null(slot_at(&fa, res.slot));
		zassert_mem_equal(slot_at(&fa, res.slot)->k_slot, res.key, 16);
		stored();
		zassert_false(eq_gpair_finished(&gp));
		eq_gpair_cancel(&gp);
		zassert_false(eq_gpair_active(&gp));
		zassert_equal(flash_n, lost != 0 ? 1u : 0u, "the old slot");
		no_keys_left();
	}
}

/* No store works while it groups: the grouping is made all the same. */
ZTEST(eq_gpair, test_failed_store_does_not_stop_the_grouping)
{
	struct eq_gpair_old res;

	flash_fails = true;
	group(&res, NULL);
	zassert_equal(flash_n, 0u);
	zassert_not_null(slot_at(&fa, res.slot));
}

/* The front goes off the air after it confirmed the slot. The failure is
 * shown, the rear gives the clean-up up after 2 s, and the slot is stored;
 * the next grouping with the front removes it. */
ZTEST(eq_gpair, test_front_gone_then_the_next_grouping_removes_it)
{
	struct eq_gpair_old res;
	uint8_t left;

	join_begins();                  /* Request Control reached it */
	left = gp.ctl.slot;
	front_gone = true;
	while (eq_gpair_running(&gp)) {
		air(SLOT_MS, false);
	}
	zassert_equal(gp.state, EQ_GPAIR_FAILED);
	zassert_true(clean_done() <= EQ_GPAIR_CLEAN_SILENT_MS + 2 * SLOT_MS);
	no_keys_left();
	zassert_equal(flash_n, 1u);
	zassert_equal(flash_left[0].devnum, FRONT_A);
	zassert_equal(flash_left[0].slot, left);
	zassert_not_null(slot_at(&fa, left), "confirmed: the front keeps it");

	air(70000, false);
	front_gone = false;
	group(&res, NULL);
	zassert_equal(gp.n_removed, 1u);
	zassert_is_null(slot_at(&fa, left));
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
	zassert_equal(flash_n, 0u);
	mem_slot = follow();
	zassert_equal(mem_slot, res.slot);
}

/* The removal ran and its answer was lost: a front that takes the tries and
 * says nothing no longer holds the slot, so no record stays. When the
 * tries themselves are lost, the slot is there and the record stays. */
ZTEST(eq_gpair, test_lost_removal_and_lost_removal_answer)
{
	deaf_steps = T_BIT(T_STEP_SET_ROLE) | T_BIT(T_STEP_REMOVE_SELF);
	zassert_equal(attempt(NULL), EQ_GPAIR_FAILED);
	(void)clean_done();
	zassert_equal(radiant_act_used_slots(&fa.core), 0);
	zassert_equal(flash_n, 0u);

	air(70000, false);
	deaf_steps = T_BIT(T_STEP_SET_ROLE);
	lost_steps = T_BIT(T_STEP_REMOVE_SELF);
	zassert_equal(attempt(NULL), EQ_GPAIR_FAILED);
	(void)clean_done();
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
	zassert_equal(flash_n, 1u);
}

/* A leftover whose answers are all unheard goes all the same: its removal is
 * sent after a silent Request Control the front's radio took. */
ZTEST(eq_gpair, test_leftover_removed_with_its_answers_lost)
{
	struct eq_gpair_old res;
	uint8_t left;

	deaf_steps = T_BIT(T_STEP_SET_ROLE);
	lost_steps = T_BIT(T_STEP_REMOVE_SELF);
	zassert_equal(attempt(NULL), EQ_GPAIR_FAILED);
	(void)clean_done();
	zassert_equal(flash_n, 1u);
	left = flash_left[0].slot;
	air(70000, false);
	lost_steps = 0;
	deaf_steps = T_BIT(T_STEP_RC_LEFT) | T_BIT(T_STEP_REMOVE_LEFT);
	group(&res, NULL);
	zassert_is_null(slot_at(&fa, left));
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
	zassert_equal(flash_n, 0u);
}

/* The front restarts between the failure and the clean-up: the slot has no
 * control session under the new id, so Request Control goes first. */
ZTEST(eq_gpair, test_clean_up_after_a_front_restart)
{
	deaf_steps = T_BIT(T_STEP_SET_ROLE);
	zassert_equal(attempt(NULL), EQ_GPAIR_FAILED);
	zassert_true(gp.cleaning);
	radiant_act_new_session(&fa.core, 0);
	(void)clean_done();
	zassert_equal(radiant_act_used_slots(&fa.core), 0);
	zassert_equal(flash_n, 0u);
}

/* Power lost: in the join, once the slot may be confirmed; and between the
 * grouping stored ("eq/gfwd") and its record dropped ("eq/gleft"), where the
 * record is the working grouping, never to be removed as a leftover. */
ZTEST(eq_gpair, test_power_loss)
{
	struct eq_gpair_old first;
	struct eq_gpair_old second;

	join_begins();
	memset(&gp, 0, sizeof(gp));     /* nothing but the flash is left */
	zassert_equal(flash_n, 1u);
	air(70000, false);
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
	group(&first, NULL);
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
	zassert_equal(flash_n, 0u);

	flash_n = eq_gpair_left_put(flash_left, 0, &first);
	air(70000, false);
	deaf_steps = T_BIT(T_STEP_RC_NEW);
	zassert_equal(attempt(&first), EQ_GPAIR_FAILED);
	(void)clean_done();
	zassert_not_null(slot_at(&fa, first.slot), "the grouping stays");
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
	deaf_steps = 0;
	air(70000, false);
	group(&second, &first);
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
	zassert_equal(flash_n, 0u);
}

/* A leftover the front does not know: it was wiped, and a lever has that
 * slot since. The lever stays, the record goes, the grouping is made. One of
 * another front is not touched. */
ZTEST(eq_gpair, test_leftover_the_front_no_longer_has)
{
	struct eq_gpair_old gone = { .devnum = FRONT_A, .slot = 0, .end = 129 };
	struct eq_gpair_old other = { .devnum = FRONT_B, .slot = 0, .end = 65 };
	struct eq_gpair_old res;
	uint8_t key[16];

	memset(key, 0x55, sizeof(key));
	memset(gone.key, 0xAA, sizeof(gone.key));
	memset(other.key, 0xBB, sizeof(other.key));
	zassert_equal(radiant_act_pair_radiant(&fa.core, now, key,
					       RADIANT_ACT_ROUTE_APP,
					       RADIANT_ACT_ROLE_RIDER, false), 0);
	flash_n = eq_gpair_left_put(flash_left, 0, &other);
	flash_n = eq_gpair_left_put(flash_left, flash_n, &gone);
	group(&res, NULL);
	zassert_equal(slot_at(&fa, 0)->role, RADIANT_ACT_ROLE_RIDER);
	zassert_equal(slot_at(&fa, res.slot)->role, RADIANT_ACT_ROLE_COORDINATOR);
	zassert_equal(radiant_act_used_slots(&fa.core), 2);
	zassert_equal(flash_n, 1u);
	zassert_mem_equal(&flash_left[0], &other, sizeof(other));
}

/* The front went off the air at the worst moment, twelve times over (the
 * table has 8 slots). The table is never full of the attempts' slots: the next
 * one removes them before the keys when the list of them is full. */
ZTEST(eq_gpair, test_repeated_failures_never_fill_the_table)
{
	struct eq_gpair_old res;
	int full = 0;

	for (int i = 0; i < 12; i++) {
		front_gone = false;
		zassert_ok(radiant_act_open_window(&fa.core, now,
						   RADIANT_ACT_WINDOW_APP,
						   RADIANT_ACT_LOCAL));
		zassert_ok(rear_button(&gp, NULL));
		for (int s = 0; s < 20000 && eq_gpair_running(&gp); s++) {
			air(SLOT_MS, false);
			if (gp.state == EQ_GPAIR_JOINING && gp.step_out) {
				front_gone = true;
			}
		}
		full += gp.state == EQ_GPAIR_TABLE_FULL ? 1 : 0;
		(void)clean_done();
		zassert_true(flash_n <= EQ_GPAIR_LEFT_MAX);
		air(70000, false);
	}
	zassert_equal(full, 0);
	front_gone = false;
	zassert_equal(attempt(NULL), EQ_GPAIR_GROUPED);

	/* the usual failure, the front there: not one slot is left by it */
	before(NULL);
	deaf_steps = T_BIT(T_STEP_SET_ROLE);
	for (int i = 0; i < 12; i++) {
		zassert_equal(attempt(NULL), EQ_GPAIR_FAILED, "try %d", i);
		(void)clean_done();
		zassert_equal(radiant_act_used_slots(&fa.core), 0, "try %d", i);
		air(70000, false);
	}
	deaf_steps = 0;
	group(&res, NULL);
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
}

/* *Grouped, not confirmed* is not a failure: its slot is not cleaned, and
 * the record goes once the caller has stored the grouping. */
ZTEST(eq_gpair, test_unconfirmed_is_not_cleaned)
{
	struct eq_gpair_old first;
	struct eq_gpair_old res;

	regroup_set_role_lost(&first);
	zassert_equal(gp.state, EQ_GPAIR_UNCONFIRMED);
	zassert_false(eq_gpair_active(&gp), "no clean-up");
	zassert_true(eq_gpair_result(&gp, &res));
	zassert_equal(flash_n, 2u, "until the grouping is stored");
	stored();
	zassert_equal(flash_n, 1u);
	zassert_equal(flash_left[0].slot, first.slot, "the old slot's");
	zassert_not_null(slot_at(&fa, res.slot));
	zassert_not_null(slot_at(&fa, first.slot), "not cleaned either");
}

/* The list: a front has one pairing in a slot, and a fourth record drops the
 * oldest. */
ZTEST(eq_gpair, test_leftover_list)
{
	struct eq_gpair_old l[EQ_GPAIR_LEFT_MAX];
	struct eq_gpair_old r = { .devnum = FRONT_A };
	uint8_t n = 0;

	for (uint8_t i = 0; i < 4u; i++) {
		r.slot = i;
		n = eq_gpair_left_put(l, n, &r);
	}
	zassert_equal(n, EQ_GPAIR_LEFT_MAX);
	for (uint8_t i = 0; i < n; i++) {
		zassert_equal(l[i].slot, i + 1u);
	}
	r.slot = 2;
	r.end = 77;
	n = eq_gpair_left_put(l, n, &r);
	zassert_equal(n, EQ_GPAIR_LEFT_MAX, "replaced, not added");
	zassert_equal(l[2].end, 77u);
	zassert_equal(l[0].slot, 1u);
	zassert_equal(l[1].slot, 3u);
}

/* ── Owner ruling 102 (2026-12-22): the slot a regrouping leaves behind ─── */

/* A grouping with front A (front B when `b`) that replaces `old`, up to its
 * end: neither stored by the caller nor told to eq_gpair_kept(). */
static void regroup(struct eq_gpair_old *res, const struct eq_gpair_old *old,
		    bool b, enum eq_gpair_state want)
{
	struct side *f = b ? &fb : &fa;

	air(70000, false);              /* the last window is over */
	zassert_ok(radiant_act_open_window(&f->core, now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, old));
	until_done(EQ_GPAIR_ACTION_MS + 1000, b);
	zassert_equal(gp.state, want, "state %s", eq_gpair_state_name(gp.state));
	zassert_true(eq_gpair_result(&gp, res));
	zassert_equal(res->devnum, f->devnum);
}

static void is_left(uint8_t i, const struct eq_gpair_old *r)
{
	zassert_true(flash_n > i, "record %u of %u", i, flash_n);
	zassert_equal(flash_left[i].devnum, r->devnum);
	zassert_equal(flash_left[i].slot, r->slot);
	zassert_mem_equal(flash_left[i].key, r->key, sizeof(r->key));
	zassert_true(flash_left[i].end >= r->end, "no counter is used twice");
}

/* The old slot's Request Control never arrives, or its removal: the grouping is made, the old slot is a
 * leftover, and the next grouping removes it. The front refuses a counter it
 * has had, so the removal also shows that the record goes on after those the
 * old slot's own steps used. */
ZTEST(eq_gpair, test_regroup_old_slot_unanswered_goes_next_time)
{
	static const struct {
		uint32_t lost, deaf;
	} c[] = {
		{ T_BIT(T_STEP_RC_LEFT), 0 },
		{ T_BIT(T_STEP_REMOVE_LEFT), 0 },
		{ T_BIT(T_STEP_REMOVE_LEFT), T_BIT(T_STEP_RC_LEFT) },
	};
	struct eq_gpair_old first;
	struct eq_gpair_old second;
	struct eq_gpair_old third;

	for (size_t i = 0; i < ARRAY_SIZE(c); i++) {
		before(NULL);
		group(&first, NULL);
		lost_steps = c[i].lost;
		deaf_steps = c[i].deaf;
		regroup(&second, &first, false, EQ_GPAIR_GROUPED);
		stored();
		zassert_equal(radiant_act_used_slots(&fa.core), 2, "case %u",
			      (unsigned int)i);
		zassert_equal(flash_n, 1u, "case %u", (unsigned int)i);
		is_left(0, &first);
		zassert_true(flash_left[0].end > first.end, "case %u: %u",
			     (unsigned int)i, flash_left[0].end);

		lost_steps = 0;
		deaf_steps = 0;
		regroup(&third, &second, false, EQ_GPAIR_GROUPED);
		stored();
		zassert_equal(gp.n_removed, 2u, "case %u", (unsigned int)i);
		zassert_is_null(slot_at(&fa, first.slot));
		zassert_equal(radiant_act_used_slots(&fa.core), 1);
		zassert_equal(flash_n, 0u);
	}
}

/* The removal ran. Its answers all lost, with the tries acknowledged: gone,
 * as for any leftover. */
ZTEST(eq_gpair, test_regroup_old_slot_removed_unheard_is_gone)
{
	struct eq_gpair_old first;
	struct eq_gpair_old second;

	group(&first, NULL);
	deaf_steps = T_BIT(T_STEP_REMOVE_LEFT);
	regroup(&second, &first, false, EQ_GPAIR_GROUPED);
	stored();
	zassert_is_null(slot_at(&fa, first.slot));
	zassert_equal(flash_n, 0u);
}

/* The rear moves to another front, the old one still in range: its slot there
 * goes too, but only after the new grouping is made and stored. */
ZTEST(eq_gpair, test_regroup_with_another_front_frees_the_old_one)
{
	struct eq_gpair_old on_a;
	struct eq_gpair_old on_b;

	group(&on_a, NULL);
	regroup(&on_b, &on_a, true, EQ_GPAIR_GROUPED);
	zassert_not_null(slot_at(&fa, on_a.slot));
	stored();
	zassert_is_null(slot_at(&fa, on_a.slot));
	zassert_equal(follow(), 0xFF, "front A follows nobody");
	zassert_not_null(slot_at(&fb, on_b.slot));
	zassert_equal(flash_n, 0u);
}

/* The old front out of range: its slot is a leftover. It is removed when that
 * front is heard again (eq_gpair_release()), or at the next grouping with
 * it. */
ZTEST(eq_gpair, test_regroup_with_another_front_out_of_range)
{
	struct eq_gpair_old on_a;
	struct eq_gpair_old on_b;
	struct eq_gpair_old left[EQ_GPAIR_LEFT_MAX];

	for (int heard = 0; heard < 2; heard++) {
		before(NULL);
		group(&on_a, NULL);
		off_air = &fa;
		regroup(&on_b, &on_a, true, EQ_GPAIR_GROUPED);
		stored();
		zassert_not_null(slot_at(&fa, on_a.slot));
		zassert_equal(flash_n, 1u);
		is_left(0, &on_a);

		off_air = NULL;
		if (heard != 0) {
			memcpy(left, flash_left, sizeof(left));
			zassert_false(eq_gpair_release(&gp, FRONT_B, &on_b, left,
						       flash_n, left_flash, NULL),
				      "nothing left at front B");
			zassert_true(eq_gpair_release(&gp, FRONT_A, &on_b, left,
						      flash_n, left_flash, NULL));
			zassert_equal(eq_gpair_target(&gp), FRONT_A);
			zassert_false(eq_gpair_finished(&gp));
			while (eq_gpair_active(&gp)) {
				air(SLOT_MS, true);
			}
			no_keys_left();
			zassert_equal(gp.state, EQ_GPAIR_GROUPED, "still");
			zassert_equal(radiant_act_used_slots(&fa.core), 0);
			zassert_equal(flash_n, 0u);
		} else {
			struct eq_gpair_old again;

			off_air = &fb;
			regroup(&again, &on_b, false, EQ_GPAIR_GROUPED);
			stored();
			zassert_equal(radiant_act_used_slots(&fa.core), 1);
			zassert_equal(flash_n, 1u);
			is_left(0, &on_b);
		}
		zassert_not_null(slot_at(&fb, on_b.slot));
	}
}

/* *Grouped, not confirmed*: the old slot is a leftover beside the grouping, and when the link gives that up (ruling
 * 41) both are, for the next grouping to remove. */
ZTEST(eq_gpair, test_regroup_unconfirmed_keeps_the_old_slot)
{
	struct eq_gpair_old first;
	struct eq_gpair_old second;
	struct eq_gpair_old third;

	group(&first, NULL);
	lost_steps = T_BIT(T_STEP_SET_ROLE);
	regroup(&second, &first, false, EQ_GPAIR_UNCONFIRMED);
	stored();
	zassert_equal(flash_n, 1u);
	is_left(0, &first);

	flash_n = eq_gpair_left_put(flash_left, flash_n, &second);
	lost_steps = 0;
	regroup(&third, NULL, false, EQ_GPAIR_GROUPED);
	stored();
	zassert_equal(gp.n_removed, 2u);
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
	zassert_not_null(slot_at(&fa, third.slot));
	zassert_equal(flash_n, 0u);
}

/* Power lost before the new grouping is stored, and after it with the
 * leftovers not yet told: either way the flash names both slots, and the next
 * grouping leaves only its own. */
ZTEST(eq_gpair, test_regroup_power_loss)
{
	struct eq_gpair_old first;
	struct eq_gpair_old second;
	struct eq_gpair_old third;

	for (int after = 0; after < 2; after++) {
		before(NULL);
		group(&first, NULL);
		regroup(&second, &first, false, EQ_GPAIR_GROUPED);
		memset(&gp, 0, sizeof(gp));
		zassert_equal(flash_n, 2u);
		is_left(0, &first);
		is_left(1, &second);
		first.end = flash_left[0].end;  /* as "eq/gfwd" has it */
		second.end += 640u;             /* the link ran on it */

		regroup(&third, after != 0 ? &second : &first, false,
			EQ_GPAIR_GROUPED);
		stored();
		zassert_equal(radiant_act_used_slots(&fa.core), 1);
		zassert_not_null(slot_at(&fa, third.slot));
		zassert_equal(flash_n, 0u);
	}
}

/* The bound: 3 stored, always (left_flash()). A record is dropped only when
 * more than 3 are left at the end, and then the oldest; one this grouping
 * removes makes room, the oldest too. */
ZTEST(eq_gpair, test_regroup_with_a_full_list)
{
	struct eq_gpair_old b[3];
	struct eq_gpair_old first;
	struct eq_gpair_old second;
	struct eq_gpair_old third;

	for (uint8_t i = 0; i < 3u; i++) {
		b[i] = (struct eq_gpair_old){ .devnum = FRONT_B, .slot = i,
					      .end = 65 };
		memset(b[i].key, 0xB0 + i, sizeof(b[i].key));
	}
	group(&first, NULL);
	flash_n = eq_gpair_left_put(flash_left, 0, &b[0]);
	flash_n = eq_gpair_left_put(flash_left, flash_n, &b[1]);
	lost_steps = T_BIT(T_STEP_RC_LEFT);
	regroup(&second, &first, false, EQ_GPAIR_GROUPED);
	stored();
	zassert_equal(flash_n, 3u);
	is_left(0, &b[0]);              /* room for all three */
	is_left(1, &b[1]);
	is_left(2, &first);

	/* four once the grouping is made: the oldest record goes, this
	 * front's. Its slot stays, but the front follows another one and runs
	 * nothing of it */
	lost_steps = 0;
	flash_left[2] = b[1];
	flash_left[1] = b[0];
	flash_left[0] = first;
	flash_left[0].end += 640u;
	regroup(&third, &second, false, EQ_GPAIR_GROUPED);
	stored();
	zassert_not_null(slot_at(&fa, first.slot));
	zassert_is_null(slot_at(&fa, second.slot));
	zassert_equal(flash_n, 2u);
	is_left(0, &b[0]);
	is_left(1, &b[1]);

	/* three of the other front: the oldest goes */
	flash_n = 0;
	for (uint8_t i = 0; i < 3u; i++) {
		flash_n = eq_gpair_left_put(flash_left, flash_n, &b[i]);
	}
	lost_steps = T_BIT(T_STEP_RC_LEFT);
	regroup(&first, &third, false, EQ_GPAIR_GROUPED);
	stored();
	zassert_equal(flash_n, 3u);
	is_left(0, &b[1]);
	is_left(1, &b[2]);
	is_left(2, &third);
}

/* A leftover whose next counters cannot be stored sends nothing: a reboot
 * would use them again. The grouping goes on, and the record stays. */
ZTEST(eq_gpair, test_leftover_counters_are_stored_before_use)
{
	struct eq_gpair_old first;
	struct eq_gpair_old second;
	struct eq_gpair_old third;
	struct eq_gpair_old was;

	group(&first, NULL);
	lost_steps = T_BIT(T_STEP_RC_LEFT);
	regroup(&second, &first, false, EQ_GPAIR_GROUPED);
	stored();
	zassert_equal(flash_n, 1u);
	was = flash_left[0];

	lost_steps = 0;
	flash_fails = true;
	regroup(&third, &second, false, EQ_GPAIR_GROUPED);
	stored();
	zassert_not_null(slot_at(&fa, first.slot), "nothing was sent for it");
	zassert_mem_equal(&flash_left[0], &was, sizeof(was));

	flash_fails = false;
	(void)follow();
	regroup(&second, &third, false, EQ_GPAIR_GROUPED);
	stored();
	zassert_is_null(slot_at(&fa, first.slot));
	/* and the one whose record no flash took: it can command nobody */
	zassert_equal(radiant_act_used_slots(&fa.core), 2);
	zassert_equal(follow(), second.slot);
	zassert_equal(flash_n, 0u);
}

/* ── Owner ruling 105 (2026-12-23): confirm the new one first ───────────── */

/* The rear's link on `rec`, for `ms`: true when it is ready. */
static bool link_works(struct eq_gpair_old *rec, int64_t ms)
{
	bool ready;

	eq_fwd_primary_init(&pri, rec->key, rec->slot, rec->devnum, rec->end,
			    NULL, NULL);
	member_follows();
	for (int i = 0; i < RUN_SLOTS(ms) && !eq_fwd_primary_ready(&pri); i++) {
		link_run(1);
	}
	ready = eq_fwd_primary_ready(&pri);
	rec->end = pri.ctl.reserved_end;
	return ready;
}

/* Riders (levers) in the front's table until an app has room `room`. */
static void riders(uint8_t room)
{
	uint8_t key[16];

	for (uint8_t i = 0; i < 16u && radiant_act_room_for(
		     &fa.core, RADIANT_ACT_ROLE_CONFIG_APP) > room; i++) {
		memset(key, 0x30 + i, sizeof(key));
		zassert_true(radiant_act_pair_radiant(&fa.core, now, key,
						      RADIANT_ACT_ROUTE_APP,
						      RADIANT_ACT_ROLE_RIDER,
						      false) >= 0);
	}
	zassert_equal(radiant_act_room_for(&fa.core, RADIANT_ACT_ROLE_CONFIG_APP),
		      room);
}

/* A regrouping that ends early, at each point it can: the old slot is there,
 * the front follows it, and the old link runs. Nothing of the attempt stays. */
ZTEST(eq_gpair, test_failure_at_every_step_keeps_the_old_group)
{
	enum { NO_WINDOW, KEYS_SILENT, RC_LOST, RC_UNHEARD, JOIN_GONE, STOP_KEYS,
	       STOP_JOIN, STOP_ROLE, ROLE_REFUSED, KEYS_RESTART, N };
	struct eq_gpair_old first;

	for (int c = 0; c < N; c++) {
		bool done = false;

		before(NULL);
		group(&first, NULL);
		zassert_true(link_works(&first, 5000));
		(void)eq_gpair_follow_proven(&gf);
		air(70000, false);
		if (c != NO_WINDOW) {
			zassert_ok(radiant_act_open_window(
				&fa.core, now, RADIANT_ACT_WINDOW_APP,
				RADIANT_ACT_LOCAL));
		}
		lost_steps = c == RC_LOST ? T_BIT(T_STEP_RC_NEW) : 0u;
		deaf_steps = c == RC_UNHEARD ? T_BIT(T_STEP_RC_NEW) : 0u;
		zassert_ok(rear_button(&gp, &first));
		for (int i = 0; i < 20000 && eq_gpair_running(&gp); i++) {
			bool keys = gp.state == EQ_GPAIR_EXCHANGING;
			bool join = gp.state == EQ_GPAIR_JOINING && gp.step_out;
			bool role = join && gp.step == T_STEP_SET_ROLE;

			if (done) {
				/* once */
			} else if (c == KEYS_SILENT && keys) {
				front_gone = done = true;
			} else if (c == JOIN_GONE && join) {
				front_gone = done = true;
			} else if (c == STOP_KEYS && keys) {
				eq_gpair_cancel(&gp);
				done = true;
			} else if ((c == STOP_JOIN && join) ||
				   (c == STOP_ROLE && role)) {
				eq_gpair_cancel(&gp);
				done = true;
			} else if (c == ROLE_REFUSED && join &&
				   !slot_at(&fa, gp.ctl.slot)->pending) {
				fa.core.slots[gp.ctl.slot].role =
					RADIANT_ACT_ROLE_HEAD_UNIT;
				done = true;
			} else if (c == KEYS_RESTART && keys) {
				radiant_act_power_loss(&fa.core, now, 0);
				radiant_act_new_session(&fa.core, 0);
				done = true;
			}
			(void)follow();
			if (eq_gpair_running(&gp)) {
				air(SLOT_MS, false);
			}
		}
		zassert_false(eq_gpair_running(&gp), "case %d", c);
		zassert_true(gp.state == EQ_GPAIR_FAILED ||
				     gp.state == EQ_GPAIR_NO_WINDOW,
			     "case %d: %s", c, eq_gpair_state_name(gp.state));
		zassert_false(eq_gpair_old_lent(&gp), "case %d", c);
		(void)clean_done();
		no_keys_left();
		front_gone = false;
		air(RADIANT_ACT_PAIR_PENDING_MS, false);
		zassert_not_null(slot_at(&fa, first.slot), "case %d", c);
		zassert_mem_equal(slot_at(&fa, first.slot)->k_slot, first.key, 16);
		zassert_equal(follow(), first.slot, "case %d", c);
		zassert_equal(radiant_act_used_slots(&fa.core), 1u + flash_n,
			      "case %d: a slot nobody knows", c);
		first.end += 64u;       /* as "eq/gfwd" has it */
		zassert_true(link_works(&first, 5000), "case %d", c);
	}
}

/* The front restarts in the join: its slot is confirmed and stored, so the
 * grouping goes on under the new session. The rear restarts there: the old
 * group is what it has stored, and the attempt's slot is a leftover. */
ZTEST(eq_gpair, test_a_restart_in_the_join)
{
	struct eq_gpair_old first;
	struct eq_gpair_old second;

	for (int rear_too = 0; rear_too < 2; rear_too++) {
		before(NULL);
		group(&first, NULL);
		zassert_true(link_works(&first, 5000));
		(void)eq_gpair_follow_proven(&gf);
		air(70000, false);
		zassert_ok(radiant_act_open_window(&fa.core, now,
						   RADIANT_ACT_WINDOW_APP,
						   RADIANT_ACT_LOCAL));
		zassert_ok(rear_button(&gp, &first));
		for (int i = 0; i < 20000 && !(gp.state == EQ_GPAIR_JOINING &&
					       gp.step_out); i++) {
			air(SLOT_MS, false);
		}
		if (rear_too != 0) {
			memset(&gp, 0, sizeof(gp));
			air(70000, false);
			zassert_equal(follow(), first.slot);
			first.end += 64u;
			zassert_true(link_works(&first, 5000));
			zassert_equal(flash_n, 1u, "the attempt's slot");
			continue;
		}
		radiant_act_power_loss(&fa.core, now, 0);
		radiant_act_new_session(&fa.core, 0);
		until_done(EQ_GPAIR_ACTION_MS, false);
		zassert_equal(gp.state, EQ_GPAIR_GROUPED);
		zassert_true(eq_gpair_result(&gp, &second));
		stored();
		zassert_is_null(slot_at(&fa, first.slot));
		zassert_equal(follow(), second.slot);
		zassert_true(link_works(&second, 5000));
	}
}

/* Set Role never ran and the attempt is given up: the front kept following the
 * old slot all the time (nothing to come back from). It ran, and the new slot
 * is removed: the front goes back by itself. */
ZTEST(eq_gpair, test_front_goes_back_when_the_new_slot_goes)
{
	struct eq_gpair_old first;

	group(&first, NULL);
	zassert_true(link_works(&first, 5000));
	zassert_true(eq_gpair_follow_proven(&gf));
	air(70000, false);
	/* another rear, which holds no slot here: Set Role ran, unheard */
	deaf_steps = T_BIT(T_STEP_SET_ROLE);
	zassert_equal(attempt(NULL), EQ_GPAIR_FAILED);
	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_JOINED);
	(void)clean_done();
	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_BACK);
	zassert_equal(gf.cur, first.slot);
	first.end += 64u;
	zassert_true(link_works(&first, 5000), "the old rear shifts again");
}

/* Room for one slot, which the front keeps for its app: Set Role is refused.
 * An older leftover of this rear makes the room, and the old grouping's slot
 * is not touched before the new one is made. */
ZTEST(eq_gpair, test_nearly_full_table_leftover_goes_first)
{
	struct eq_gpair_old first;
	struct eq_gpair_old second;
	struct eq_gpair_old third;

	group(&first, NULL);
	lost_steps = T_BIT(T_STEP_RC_LEFT);
	regroup(&second, &first, false, EQ_GPAIR_GROUPED);
	stored();
	lost_steps = 0;
	zassert_equal(flash_n, 1u);
	air(70000, false);
	riders(1);
	lost_steps = T_BIT(T_STEP_RC_OLD) | T_BIT(T_STEP_LEND_OLD);
	regroup(&third, &second, false, EQ_GPAIR_GROUPED);
	zassert_false(eq_gpair_old_lent(&gp));
	zassert_equal(gp.n_removed, 1u);
	zassert_is_null(slot_at(&fa, first.slot));
	zassert_not_null(slot_at(&fa, second.slot), "works until now");
	stored();
	zassert_is_null(slot_at(&fa, second.slot));
	zassert_equal(follow(), third.slot);
}

/* The same with no leftover: the old slot takes the app's place, after it answered
 * its key. It is in the table until the new grouping is made and stored. */
ZTEST(eq_gpair, test_nearly_full_table_lends_the_old_slot)
{
	struct eq_gpair_old first;
	struct eq_gpair_old second;
	uint8_t used;
	bool was_lent = false;

	group(&first, NULL);
	air(70000, false);
	riders(1);
	used = radiant_act_used_slots(&fa.core);
	zassert_ok(radiant_act_open_window(&fa.core, now,
					   RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, &first));
	for (int i = 0; i < 20000 && eq_gpair_running(&gp); i++) {
		const struct radiant_act_slot *s;

		air(SLOT_MS, false);
		s = slot_at(&fa, first.slot);
		zassert_not_null(s, "never without its slot");
		zassert_mem_equal(s->k_slot, first.key, 16);
		if (s->role == RADIANT_ACT_ROLE_CONFIG_APP &&
		    eq_gpair_running(&gp)) {
			zassert_equal(n_lent, 1u, "stored first");
			was_lent = true;
		}
		if (gp.state == EQ_GPAIR_JOINING && was_lent) {
			zassert_equal(radiant_act_room_for(
					      &fa.core, RADIANT_ACT_ROLE_RIDER), 0,
				      "no place for another controller");
		}
	}
	zassert_true(was_lent);
	zassert_equal(gp.state, EQ_GPAIR_GROUPED, "state %s",
		      eq_gpair_state_name(gp.state));
	zassert_true(eq_gpair_result(&gp, &second));
	zassert_equal(follow(), second.slot);
	stored();
	zassert_equal(radiant_act_used_slots(&fa.core), used, "the riders stay");
	zassert_is_null(slot_at(&fa, first.slot));
	zassert_equal(slot_at(&fa, second.slot)->role,
		      RADIANT_ACT_ROLE_COORDINATOR);
	zassert_equal(flash_n, 0u);
	zassert_true(link_works(&second, 5000));
}

/* The link after an old slot was lent, as kind_shifting.c's gp_verify_fn() has it:
 * `rec` is stored, and the front refuses it: the other record, once. Where it
 * works in the end, 0xFF nowhere. */
static uint8_t lent_link(const struct eq_gpair_old *rec,
			 const struct eq_gpair_old *other, uint8_t lent_slot)
{
	for (int turn = 0; turn < 2 && rec != NULL; turn++) {
		eq_fwd_primary_init(&pri, rec->key, rec->slot, rec->devnum,
				    rec->end + 64u, NULL, NULL);
		eq_fwd_primary_verify_role(&pri);
		pri.vr_room = lent_slot == rec->slot;
		member_follows();
		for (int i = 0; i < RUN_SLOTS(40000) &&
				eq_fwd_primary_verified(&pri) ==
					EQ_FWD_VERIFY_PENDING; i++) {
			link_run(1);
			if (follow() != mem.slot) {
				member_follows();
			}
		}
		if (eq_fwd_primary_ready(&pri)) {
			zassert_equal(slot_at(&fa, rec->slot)->role,
				      RADIANT_ACT_ROLE_COORDINATOR);
			zassert_equal(follow(), rec->slot);
			return rec->slot;
		}
		rec = other;
	}
	return 0xFFu;
}

/* Every way the grouping can end while the old slot is lent. It is still there, with
 * its key, and the link makes one of the two slots work again with nobody asked. */
ZTEST(eq_gpair, test_a_lent_slot_gets_its_role_back)
{
	enum { STOP, REFUSED, STAYS_FULL, ROLE_NEVER, ROLE_UNHEARD, LEND_NEVER,
	       LEND_UNHEARD, LEND_REFUSED, FRONT_GONE, FRONT_RESTARTS,
	       REAR_RESTARTS, REAR_RESTARTS_MADE, REAR_RESTARTS_GONE, NO_FLASH, N };
	struct eq_gpair_old first;
	struct eq_gpair_old mine;
	struct eq_gpair_old res;

	for (int c = 0; c < N; c++) {
		bool done = false;
		bool restarted = false;
		uint8_t works;

		before(NULL);
		group(&first, NULL);
		zassert_true(link_works(&first, 5000));
		(void)eq_gpair_follow_proven(&gf);
		air(70000, false);
		riders(1);
		zassert_ok(radiant_act_open_window(&fa.core, now,
						   RADIANT_ACT_WINDOW_APP,
						   RADIANT_ACT_LOCAL));
		zassert_ok(rear_button(&gp, &first));
		lend_fails = c == NO_FLASH;
		lost_steps = c == LEND_NEVER ? T_BIT(T_STEP_LEND_OLD) : 0u;
		deaf_steps = c == LEND_UNHEARD ? T_BIT(T_STEP_LEND_OLD) : 0u;
		for (int i = 0; i < 20000 && eq_gpair_running(&gp) && !restarted;
		     i++) {
			const struct radiant_act_slot *o = slot_at(&fa, first.slot);
			bool is = o->role == RADIANT_ACT_ROLE_CONFIG_APP;

			(void)eq_gpair_result(&gp, &mine);
			if (gp.ctl_on) {
				mine.devnum = FRONT_A;
				mine.slot = gp.ctl.slot;
				memcpy(mine.key, gp.ctl.k_slot, 16);
				mine.end = gp.ctl.reserved_end;
			}
			if (c == LEND_REFUSED && !done &&
			    gp.step == T_STEP_RC_OLD) {
				fa.core.slots[gp.ctl.slot].role =
					RADIANT_ACT_ROLE_RIDER;
				done = true;
			}
			if (is && !done) {
				done = true;
				switch (c) {
				case STOP:
					eq_gpair_cancel(&gp);
					break;
				case REFUSED:
					fa.core.slots[gp.ctl.slot].role =
						RADIANT_ACT_ROLE_HEAD_UNIT;
					break;
				case STAYS_FULL:
					/* someone made it a rider's */
					fa.core.slots[first.slot].role =
						RADIANT_ACT_ROLE_RIDER;
					break;
				case ROLE_NEVER:
					lost_steps = T_BIT(T_STEP_SET_ROLE);
					break;
				case ROLE_UNHEARD:
				case REAR_RESTARTS_MADE:
					deaf_steps = T_BIT(T_STEP_SET_ROLE);
					done = c == ROLE_UNHEARD;
					break;
				case FRONT_GONE:
					front_gone = true;
					break;
				case FRONT_RESTARTS:
					radiant_act_power_loss(&fa.core, now, 0);
					radiant_act_new_session(&fa.core, 0);
					break;
				case REAR_RESTARTS:
				case REAR_RESTARTS_GONE:
					restarted = true;
					break;
				default:
					break;
				}
			}
			if (c == REAR_RESTARTS_MADE && gp.ctl_on &&
			    slot_at(&fa, gp.ctl.slot) != NULL &&
			    slot_at(&fa, gp.ctl.slot)->role ==
				    RADIANT_ACT_ROLE_COORDINATOR) {
				restarted = true;
			}
			if (!restarted && eq_gpair_running(&gp)) {
				(void)follow();
				air(SLOT_MS, false);
			}
			zassert_not_null(slot_at(&fa, first.slot), "case %d", c);
			zassert_mem_equal(slot_at(&fa, first.slot)->k_slot,
					  first.key, 16);
		}
		lost_steps = 0;
		deaf_steps = 0;
		if (restarted) {
			memset(&gp, 0, sizeof(gp)); /* what flash has goes on */
			zassert_equal(n_lent, 1u);
			zassert_equal(flash_n, 1u);
			if (c == REAR_RESTARTS_GONE) {
				/* in the clean-up: the new slot is no more */
				memset(&fa.core.slots[mine.slot], 0,
				       sizeof(fa.core.slots[0]));
			}
			works = c == REAR_RESTARTS_GONE
					? lent_link(&first, NULL, first.slot)
					: lent_link(&mine, &first, first.slot);
			zassert_equal(works, c == REAR_RESTARTS_GONE ? first.slot
								      : mine.slot,
				      "case %d", c);
			continue;
		}
		zassert_false(eq_gpair_running(&gp), "case %d", c);
		if (gp.state == EQ_GPAIR_GROUPED) {
			zassert_true(c == FRONT_RESTARTS || c == LEND_UNHEARD,
				     "case %d", c);
			zassert_true(eq_gpair_result(&gp, &res));
			stored();
			zassert_is_null(slot_at(&fa, first.slot));
			zassert_true(link_works(&res, 5000), "case %d", c);
			continue;
		}
		if (gp.state == EQ_GPAIR_UNCONFIRMED) {
			zassert_true(c == ROLE_NEVER || c == ROLE_UNHEARD,
				     "case %d", c);
			zassert_equal(eq_gpair_prev_slot(&gp), first.slot);
			zassert_true(eq_gpair_result(&gp, &res));
			stored();
			zassert_equal(lent_link(&res, &first, first.slot),
				      res.slot, "case %d", c);
			continue;
		}
		zassert_equal(gp.state, c == STOP || c == REFUSED || c == FRONT_GONE
						? EQ_GPAIR_FAILED
						: EQ_GPAIR_TABLE_FULL,
			      "case %d: %s", c, eq_gpair_state_name(gp.state));
		zassert_equal(eq_gpair_old_lent(&gp), c != NO_FLASH, "case %d", c);
		(void)clean_done();
		no_keys_left();
		zassert_equal(flash_n, c == FRONT_GONE ? 1u : 0u, "case %d", c);
		if (c == FRONT_GONE) {
			front_gone = false;     /* the new slot is there too */
			zassert_equal(lent_link(&first, &mine, first.slot),
				      first.slot);
		} else if (c == NO_FLASH) {
			zassert_equal(slot_at(&fa, first.slot)->role,
				      RADIANT_ACT_ROLE_COORDINATOR);
			first.end += 64u;
			zassert_true(link_works(&first, 5000));
		} else if (c == STAYS_FULL) {
			/* a rider's slot may not: nothing works, and the link
			 * does not say that it does */
			zassert_equal(lent_link(&first, NULL, first.slot), 0xFFu);
			zassert_false(eq_fwd_primary_ready(&pri));
		} else {
			zassert_equal(lent_link(&first, NULL, first.slot),
				      first.slot, "case %d", c);
		}
	}
}

/* The new slot is still in the table when the link asks for the old one's role: the
 * front has no room for that yet, and it is asked again until it is gone. */
ZTEST(eq_gpair, test_a_lent_slot_waits_for_the_room)
{
	struct eq_gpair_old first;
	int other;

	for (int room = 0; room < 2; room++) {
		uint8_t key[16];

		before(NULL);
		group(&first, NULL);
		zassert_true(link_works(&first, 5000));
		air(70000, false);
		riders(1);
		memset(key, 0x55, sizeof(key));
		other = radiant_act_pair_radiant(&fa.core, now, key,
						 RADIANT_ACT_ROUTE_APP,
						 RADIANT_ACT_ROLE_CONFIG_APP, false);
		zassert_true(other >= 0);
		fa.core.slots[first.slot].role = RADIANT_ACT_ROLE_CONFIG_APP;
		fa.core.slots[other].role = RADIANT_ACT_ROLE_COORDINATOR;
		/* the front follows the old slot: nobody was heard on the other */
		eq_fwd_primary_init(&pri, first.key, first.slot, first.devnum,
				    first.end + 64u, NULL, NULL);
		eq_fwd_primary_verify_role(&pri);
		pri.vr_room = room == 1;
		mem_slot = first.slot;
		radiant_act_shifting_set_primary_slot(&fa.core, first.slot);
		eq_fwd_member_init(&mem, first.slot);
		link_run(RUN_SLOTS(4000));
		if (room == 0) {
			zassert_equal(eq_fwd_primary_verified(&pri),
				      EQ_FWD_VERIFY_FAILED);
			continue;
		}
		zassert_equal(eq_fwd_primary_verified(&pri), EQ_FWD_VERIFY_PENDING);
		memset(&fa.core.slots[other], 0, sizeof(fa.core.slots[other]));
		link_run(RUN_SLOTS(4000));
		zassert_true(eq_fwd_primary_ready(&pri));
	}
}

/* The front follows a lent slot, also after a restart: the rear is to be heard, to
 * set its role again. That is no new grouping, and a removed one is none. */
ZTEST(eq_gpair, test_follow_a_lent_slot)
{
	int a = coordinator(1);
	int b;

	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_JOINED);
	(void)eq_gpair_follow_proven(&gf);
	zassert_false(eq_gpair_follow_lent(&gf, &fa.core));
	fa.core.slots[a].role = RADIANT_ACT_ROLE_CONFIG_APP;
	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_SAME);
	zassert_true(eq_gpair_follow_lent(&gf, &fa.core));
	zassert_equal(gf.cur, a);
	fa.core.slots[a].role = RADIANT_ACT_ROLE_COORDINATOR;
	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_SAME);
	/* the new one is made, and goes again: back to the lent one */
	fa.core.slots[a].role = RADIANT_ACT_ROLE_CONFIG_APP;
	b = coordinator(2);
	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_JOINED);
	zassert_equal(gf.cur, b);
	zassert_false(eq_gpair_follow_lent(&gf, &fa.core));
	/* the new one's rear may give it up yet, whatever it commands */
	zassert_true(eq_gpair_follow_prev_lent(&gf, &fa.core));
	memset(&fa.core.slots[b], 0, sizeof(fa.core.slots[b]));
	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_BACK);
	zassert_equal(gf.cur, a);
	zassert_true(eq_gpair_follow_lent(&gf, &fa.core));
	zassert_false(eq_gpair_follow_prev_lent(&gf, &fa.core));
	/* its index given to an app of another key */
	fa.core.slots[a].key_id++;
	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_NONE);
}

/* The old slot does not answer its key, or the table has no room at all (room
 * 0, refused before any key): *table full*, the old group works on. */
ZTEST(eq_gpair, test_full_table_keeps_the_old_group)
{
	struct eq_gpair_old first;
	uint8_t used;

	for (uint8_t room = 0; room < 2u; room++) {
		before(NULL);
		group(&first, NULL);
		air(70000, false);
		riders(1);
		if (room == 0u) {
			uint8_t key[16];

			memset(key, 0x77, sizeof(key));
			zassert_true(radiant_act_pair_radiant(
				&fa.core, now, key, RADIANT_ACT_ROUTE_APP,
				RADIANT_ACT_ROLE_CONFIG_APP, false) >= 0);
		}
		used = radiant_act_used_slots(&fa.core);
		lost_steps = T_BIT(T_STEP_RC_OLD);
		zassert_equal(attempt(&first), EQ_GPAIR_TABLE_FULL);
		zassert_false(eq_gpair_old_lent(&gp));
		(void)clean_done();
		zassert_equal(radiant_act_used_slots(&fa.core), used);
		zassert_not_null(slot_at(&fa, first.slot));
		zassert_equal(follow(), first.slot);
		first.end += 64u;
		zassert_true(link_works(&first, 5000), "room %u", room);
	}
}

/* The old slot was not reached on the search channel: it goes over the link,
 * whose member follows the new slot and refuses the old one anything else. Its
 * own answer to the removal comes back, under the key that is gone. */
static void old_slot_over_the_link(bool parts)
{
	struct eq_gpair_old first;
	struct eq_gpair_old second;
	struct eq_gpair_old left[EQ_GPAIR_LEFT_MAX];
	int64_t t0;

	link_parts = parts;
	group(&first, NULL);
	(void)follow();
	lost_steps = T_BIT(T_STEP_RC_LEFT);
	regroup(&second, &first, false, EQ_GPAIR_GROUPED);
	stored();
	lost_steps = 0;
	zassert_equal(flash_n, 1u);
	zassert_true(link_works(&second, 5000));
	memcpy(left, flash_left, sizeof(left));
	zassert_true(eq_gpair_release(&gp, FRONT_A, &second, left, flash_n,
				      left_flash, NULL));
	eq_gpair_linked(&gp, now, fa.core.session_id);
	eq_fwd_primary_sent(&pri, now, true);   /* its Request Control ended */
	gp_link = true;
	t0 = now;
	while (eq_gpair_active(&gp)) {
		link_run(1);
	}
	zassert_true(now - t0 < 1000, "answered, %d ms", (int)(now - t0));
	zassert_is_null(slot_at(&fa, first.slot));
	zassert_equal(flash_n, 0u);
	zassert_equal(follow(), second.slot);
	zassert_true(eq_fwd_primary_ready(&pri), "the link runs on");
	no_keys_left();
}

ZTEST(eq_gpair, test_old_slot_goes_over_the_link)
{
	old_slot_over_the_link(false);
	before(NULL);
	old_slot_over_the_link(true);
}

/* Over the link nothing but an answer says that a slot is gone: page 62 is not
 * acknowledged, and a burst may be by another follower of the channel. The front did
 * not hear the removal, or its answer was lost: the record stays, and the next
 * grouping with the front settles it. */
ZTEST(eq_gpair, test_silence_over_the_link_keeps_the_record)
{
	for (int c = 0; c < 4; c++) {
		struct eq_gpair_old first;
		struct eq_gpair_old second;
		struct eq_gpair_old third;
		struct eq_gpair_old left[EQ_GPAIR_LEFT_MAX];
		bool deaf = (c & 1) != 0;

		before(NULL);
		link_parts = (c & 2) != 0;
		group(&first, NULL);
		(void)follow();
		lost_steps = T_BIT(T_STEP_RC_LEFT);
		regroup(&second, &first, false, EQ_GPAIR_GROUPED);
		stored();
		zassert_true(link_works(&second, 5000));
		lost_steps = deaf ? 0u : T_BIT(T_STEP_REMOVE_LEFT);
		deaf_steps = deaf ? T_BIT(T_STEP_REMOVE_LEFT) : 0u;
		memcpy(left, flash_left, sizeof(left));
		zassert_true(eq_gpair_release(&gp, FRONT_A, &second, left, flash_n,
					      left_flash, NULL));
		eq_gpair_linked(&gp, now, fa.core.session_id);
		eq_fwd_primary_sent(&pri, now, true);
		gp_link = true;
		while (eq_gpair_active(&gp)) {
			link_run(1);
		}
		gp_link = false;
		zassert_equal(slot_at(&fa, first.slot) == NULL, deaf, "case %d", c);
		zassert_equal(gp.n_removed, 0u, "case %d", c);
		zassert_equal(flash_n, 1u, "case %d: forgotten", c);
		is_left(0, &first);

		lost_steps = 0;
		deaf_steps = 0;
		second.end = pri.ctl.reserved_end;
		regroup(&third, &second, false, EQ_GPAIR_GROUPED);
		stored();
		zassert_equal(radiant_act_used_slots(&fa.core), 1, "case %d", c);
		zassert_equal(flash_n, 0u, "case %d", c);
	}
}

/* A command lent to the link: not while one is out, and not for longer than its age
 * may stand still. */
ZTEST(eq_gpair, test_one_lent_command_at_a_time)
{
	struct eq_gpair_old res;
	uint8_t cmd[24] = { 0 };
	uint8_t page[8];

	group(&res, NULL);
	link_parts = true;
	zassert_true(link_works(&res, 5000));
	link_run(RUN_SLOTS(EQ_FWD_REFRESH_MS));
	zassert_true(eq_fwd_primary_lend(&pri, now, cmd));
	zassert_false(eq_fwd_primary_lend(&pri, now, cmd), "one at a time");
	for (int i = 0; i < 5; i++) {
		zassert_true(eq_fwd_primary_part(&pri, now, page));
		zassert_equal(page[0], EQ_FWD_PAGE);
	}
	zassert_true(eq_fwd_primary_lent(&pri, now));
	zassert_false(eq_fwd_primary_lent(&pri, now + EQ_FWD_FLIGHT_MS));
}

/* Another rear takes the front over while the old one is near and sends. The
 * front runs nothing for the old one: its commands and Request Control are
 * refused, it cannot make itself the primary again, and it learns that and
 * stops. What it may do is give its slot back. */
static void take_over(bool parts)
{
	static const uint8_t role[] = { RADIANT_ACT_OP_SET_ROLE, 0,
					RADIANT_ACT_ROLE_COORDINATOR };
	struct eq_gpair_old old_rear;
	struct eq_gpair_old new_rear;
	uint8_t body[4];
	uint8_t burst[24];
	uint32_t counter;
	uint32_t bursts;
	uint8_t gear;
	const struct radiant_act_proc *p;

	link_parts = parts;
	group(&old_rear, NULL);
	zassert_true(link_works(&old_rear, 5000));
	(void)eq_gpair_follow_proven(&gf);
	air(70000, false);
	flash_n = 0;                    /* the new rear's own flash */
	group(&new_rear, NULL);
	zassert_not_equal(new_rear.slot, old_rear.slot);
	member_follows();
	zassert_equal(mem.slot, new_rear.slot);
	mem.strange = true;             /* on the old rear's channel */

	/* its link was ready, with control of this very session */
	zassert_true(eq_fwd_primary_ready(&pri));
	gear = fa.gc.gear;
	zassert_equal(radiant_act_shifting_shift_body(1u, 1, 0xFFu, body), 3u);
	zassert_ok(radiant_act_ctl_command(&pri.ctl, now, body, 3u,
					   radiant_act_max_age_code(1000), burst,
					   &counter));
	p = to_member(burst);
	zassert_not_null(p);
	zassert_equal(p->state, RADIANT_ACT_REJECTED);
	zassert_equal(p->reason, RADIANT_ACT_R_NOT_PERMITTED);
	zassert_equal(fa.gc.gear, gear);
	zassert_equal(mem.n.foreign, 1u);
	zassert_equal(slot_at(&fa, old_rear.slot)->role,
		      RADIANT_ACT_ROLE_COORDINATOR, "its slot is as it was");

	/* it starts again, and asks for control: refused, and it stops */
	old_rear.end = pri.ctl.reserved_end;
	eq_fwd_primary_init(&pri, old_rear.key, old_rear.slot, old_rear.devnum,
			    old_rear.end, NULL, NULL);
	eq_fwd_primary_session(&pri, fa.core.session_id, false);
	for (int i = 0; i < RUN_SLOTS(5000) && !eq_fwd_primary_taken(&pri); i++) {
		link_run(1);
	}
	zassert_true(eq_fwd_primary_taken(&pri), "it knows");
	zassert_false(eq_fwd_primary_ready(&pri));
	bursts = pri.n.sent;
	front_off = true;
	link_run(RUN_SLOTS(120000));
	front_off = false;
	zassert_equal(pri.n.sent, bursts, "and sends nothing more");

	/* Set Role of a slot of its own, from its channel: not even run */
	memcpy(body, role, sizeof(role));
	body[1] = old_rear.slot;
	zassert_ok(radiant_act_ctl_command(&pri.ctl, now, body, sizeof(role),
					   radiant_act_max_age_code(1000), burst,
					   &counter));
	zassert_is_null(to_member(burst));
	zassert_equal(follow(), new_rear.slot);

	/* it is grouped elsewhere: it may free its slot */
	body[0] = RADIANT_ACT_OP_REMOVE_CONTROLLER;
	body[1] = old_rear.slot;
	air(31000, false);
	zassert_ok(radiant_act_ctl_command(&pri.ctl, now, body, 2u,
					   radiant_act_max_age_code(1000), burst,
					   &counter));
	(void)to_member(burst);
	zassert_is_null(slot_at(&fa, old_rear.slot));
	zassert_equal(follow(), new_rear.slot);
	mem.strange = false;
	zassert_true(link_works(&new_rear, 5000), "the new rear shifts it");
}

ZTEST(eq_gpair, test_the_old_rear_commands_nothing_after_a_take_over)
{
	take_over(false);
	before(NULL);
	take_over(true);
}

static void page48(uint32_t session, uint8_t out[8])
{
	struct radiant_act_p48 p = { .kind = RADIANT_ACT_KIND_GEAR_CHANGER,
				     .session_id = session };

	radiant_act_p48_encode(&p, out);
}

/* The front of the grouping before, still in range, says its page 48 on this
 * rear's channel. It names no front, so both sessions are asked: the grouping
 * is not lost to it, and the rear learns that an old front is near. */
ZTEST(eq_gpair, test_old_front_in_range_does_not_take_the_link)
{
	struct eq_gpair_old res;
	uint8_t page[8];

	group(&res, NULL);
	zassert_true(link_works(&res, 5000));
	page48(fa.core.session_id ^ 0x00123456u, page);
	eq_fwd_primary_hear(&pri, now, page, 8u);
	for (int i = 0; i < RUN_SLOTS(20000) && !pri.stranger_seen; i++) {
		link_run(1);
	}
	zassert_true(pri.stranger_seen);
	for (int i = 0; i < RUN_SLOTS(5000) && !eq_fwd_primary_ready(&pri); i++) {
		link_run(1);
	}
	zassert_true(eq_fwd_primary_ready(&pri), "the own front's session");
	zassert_equal(pri.ctl.session_id, fa.core.session_id);
	eq_fwd_primary_hear(&pri, now, page, 8u);
	link_run(10);
	zassert_true(eq_fwd_primary_ready(&pri), "known: not asked again");

	/* the own front restarts: a new session, found the same way */
	radiant_act_new_session(&fa.core, 0);
	for (int i = 0; i < RUN_SLOTS(20000) &&
			(pri.ctl.session_id != fa.core.session_id ||
			 !eq_fwd_primary_ready(&pri)); i++) {
		link_run(1);
	}
	zassert_equal(pri.ctl.session_id, fa.core.session_id);
	zassert_true(eq_fwd_primary_ready(&pri));
}

/* ── Bench 2026-12-23: grouping again and again with the same front ─────── */

/* The rider groups again each time before the clean-up had its turn. The first
 * version ended in *table full* after some rounds, on account of the rear's own old
 * slots, with levers in the table sooner. */
ZTEST(eq_gpair, test_grouping_again_and_again_never_fills_the_table)
{
	for (uint8_t levers = 0; levers < 5u; levers++) {
		struct eq_gpair_old cur;
		struct eq_gpair_old next;

		before(NULL);
		group(&cur, NULL);
		for (uint8_t i = 0; i < levers; i++) {
			uint8_t key[16];

			memset(key, 0x50 + i, sizeof(key));
			zassert_true(radiant_act_pair_radiant(&fa.core, now, key,
							      RADIANT_ACT_ROUTE_APP,
							      RADIANT_ACT_ROLE_RIDER,
							      false) >= 0);
		}
		for (int i = 0; i < 12; i++) {
			regroup(&next, &cur, false, EQ_GPAIR_GROUPED);
			eq_gpair_kept(&gp);
			eq_gpair_wipe(&gp);
			zassert_equal(follow(), next.slot, "%u levers, round %d", levers, i);
			zassert_true(radiant_act_used_slots(&fa.core) <= levers + 1u + flash_n,
				     "%u levers, round %d: a slot nobody knows", levers, i);
			cur = next;
		}
		/* and the group shown works */
		zassert_true(link_works(&cur, 5000));
	}
}

/* No room, and the leftover in the way is the slot the front may still follow (the
 * grouping is not confirmed): it stays, as does the group. */
ZTEST(eq_gpair, test_no_room_keeps_the_slot_that_may_be_followed)
{
	for (int may = 0; may < 2; may++) {
		struct eq_gpair_old first;
		struct eq_gpair_old second;
		uint8_t key[16];

		before(NULL);
		group(&first, NULL);
		regroup(&second, &first, false, EQ_GPAIR_GROUPED);
		eq_gpair_kept(&gp);
		eq_gpair_wipe(&gp);
		zassert_equal(flash_n, 1u);
		air(70000, false);
		riders(1);
		memset(key, 0x77, sizeof(key));
		zassert_true(radiant_act_pair_radiant(&fa.core, now, key,
						      RADIANT_ACT_ROUTE_APP,
						      RADIANT_ACT_ROLE_CONFIG_APP, false) >= 0);
		zassert_ok(radiant_act_open_window(&fa.core, now, RADIANT_ACT_WINDOW_APP,
						   RADIANT_ACT_LOCAL));
		zassert_ok(rear_button(&gp, &second));
		if (may != 0) {
			eq_gpair_keep(&gp, first.slot);
		}
		until_done(EQ_GPAIR_ACTION_MS, false);
		zassert_equal(gp.state, may != 0 ? EQ_GPAIR_TABLE_FULL : EQ_GPAIR_GROUPED,
			      "may %d: state %s, %u removed", may,
			      eq_gpair_state_name(gp.state), gp.n_removed);
	}
}

/* The next step's burst, refused by the radio while it acknowledges the last answer,
 * goes at the next page: each cost a whole EQ_GPAIR_STEP_RETRY_MS (2026-12-23). */
ZTEST(eq_gpair, test_a_burst_the_radio_refused_goes_at_the_next_page)
{
	struct eq_gpair_old first;
	struct eq_gpair_old second;
	int64_t t0;

	radio_acks = true;
	group(&first, NULL);
	zassert_ok(radiant_act_open_window(&fa.core, now, RADIANT_ACT_WINDOW_APP,
					   RADIANT_ACT_LOCAL));
	zassert_ok(rear_button(&gp, &first));
	while (eq_gpair_running(&gp) && gp.state != EQ_GPAIR_JOINING) {
		air(SLOT_MS, false);
	}
	t0 = now;
	until_done(EQ_GPAIR_STEP_RETRY_MS, false);
	zassert_equal(gp.state, EQ_GPAIR_GROUPED, "state %s", eq_gpair_state_name(gp.state));
	zassert_true(eq_gpair_result(&gp, &second));
	eq_gpair_kept(&gp);
	zassert_true(eq_gpair_after(&gp));
	while (eq_gpair_active(&gp)) {
		air(SLOT_MS, false);
	}
	zassert_true(now - t0 < EQ_GPAIR_STEP_RETRY_MS, "%d ms", (int)(now - t0));
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
}

/* Bench 2026-12-23: a front with several slots of the same rear, from a version without
 * the record of the slot followed, went back to its lowest slot at a restart. The rear
 * held another one and was refused for good. Now: the front updated follows the slot
 * its rear commands under, and a grouping made after that survives a restart of the
 * front, and then of the rear. */
ZTEST(eq_gpair, test_several_old_slots_and_no_record)
{
	enum { UPDATED, GROUPED_AGAIN, FAILED_AGAIN, N };

	for (int c = 0; c < N; c++) {
		struct eq_gpair_old old[3];
		struct eq_gpair_old next;
		struct eq_gpair_follow flash;

		before(NULL);
		group(&old[0], NULL);
		for (int i = 1; i < 3; i++) {
			regroup(&old[i], &old[i - 1], false, EQ_GPAIR_GROUPED);
			eq_gpair_kept(&gp);
			eq_gpair_wipe(&gp);
			flash_n = 0;            /* that rear kept no list either */
		}
		zassert_equal(radiant_act_used_slots(&fa.core), 3);
		zassert_not_equal(old[2].slot, old[0].slot);

		/* the update: a restart, and no record */
		radiant_act_power_loss(&fa.core, now, 0);
		radiant_act_new_session(&fa.core, 0);
		eq_gpair_follow_init(&gf);
		if (c == UPDATED) {
			zassert_equal(follow(), old[0].slot, "one of them");
			zassert_not_equal(gf.guess, 0u);
			zassert_true(link_works(&old[2], 5000));
			zassert_equal(gf.cur, old[2].slot, "the one its rear uses");
			zassert_equal(gf.guess, 0u);
			next = old[2];
		} else if (c == GROUPED_AGAIN) {
			(void)follow();
			regroup(&next, &old[2], false, EQ_GPAIR_GROUPED);
			eq_gpair_kept(&gp);
			eq_gpair_wipe(&gp);
			zassert_equal(follow(), next.slot);
		} else {
			/* a new slot comes and goes: a guess again, not the lowest
			 * for good */
			int slot;

			(void)follow();
			slot = coordinator(9);
			zassert_equal(follow(), slot);
			fa.core.slots[slot].used = false;
			(void)follow();
			zassert_equal(gf.guess, EQ_GPAIR_GUESS_CUR);
			zassert_true(link_works(&old[2], 5000));
			next = old[2];
		}
		/* the front restarts, before the rear was heard or after */
		flash = gf;
		radiant_act_power_loss(&fa.core, now, 0);
		radiant_act_new_session(&fa.core, 0);
		gf = flash;
		zassert_equal(follow(), next.slot, "case %d", c);
		zassert_true(link_works(&next, 5000), "case %d", c);
		/* and the rear, its session with the front not known */
		next.end += 64u;
		zassert_true(link_works(&next, 5000), "case %d", c);
		/* decided: another slot's rear is refused again */
		if (c != GROUPED_AGAIN) {
			zassert_false(link_works(&old[0], 5000));
			zassert_equal(follow(), next.slot);
		}
	}
}

/* The slots left go at once, on the front's own channel, and the caller's link need
 * not wait long. */
ZTEST(eq_gpair, test_old_slots_go_at_once)
{
	struct eq_gpair_old first;
	struct eq_gpair_old second;
	struct eq_gpair_old third;
	int64_t t0;

	group(&first, NULL);
	regroup(&second, &first, false, EQ_GPAIR_GROUPED);
	eq_gpair_kept(&gp);
	eq_gpair_wipe(&gp);
	regroup(&third, &second, false, EQ_GPAIR_GROUPED);
	eq_gpair_kept(&gp);
	zassert_equal(radiant_act_used_slots(&fa.core), 3);
	t0 = now;
	zassert_true(eq_gpair_after(&gp));
	zassert_false(eq_gpair_finished(&gp), "taken");
	while (eq_gpair_active(&gp)) {
		air(SLOT_MS, false);
	}
	zassert_true(now - t0 < 500, "%d ms", (int)(now - t0));
	zassert_equal(gp.state, EQ_GPAIR_GROUPED);
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
	zassert_equal(flash_n, 0u);
	zassert_equal(follow(), third.slot);
	no_keys_left();
	zassert_true(link_works(&third, 5000));

	/* a front that does not answer: not for long, and they stay stored */
	regroup(&first, &third, false, EQ_GPAIR_GROUPED);
	eq_gpair_kept(&gp);
	lost_steps = T_BIT(T_STEP_RC_LEFT);
	t0 = now;
	zassert_true(eq_gpair_after(&gp));
	while (eq_gpair_active(&gp)) {
		air(SLOT_MS, false);
	}
	zassert_true(now - t0 <= EQ_GPAIR_AT_ONCE_MS + 100, "%d ms", (int)(now - t0));
	zassert_equal(flash_n, 1u);
	no_keys_left();
}

/* Several old slots and no record, then two new ones at once: `cur` is a guess, and so
 * is the one before it. When `cur` goes, that one is still a guess: nobody was heard
 * on it, and the first rear that commands decides. */
ZTEST(eq_gpair, test_the_slot_before_a_guess_stays_a_guess)
{
	int a = coordinator(1);
	int b = coordinator(2);

	(void)follow();
	zassert_equal(gf.guess, EQ_GPAIR_GUESS_CUR);
	zassert_equal(gf.cur, a);
	(void)coordinator(3);
	(void)coordinator(4);
	(void)follow();
	zassert_equal(gf.guess, EQ_GPAIR_GUESS_CUR | EQ_GPAIR_GUESS_PREV);
	zassert_equal(gf.prev, a);
	fa.core.slots[gf.cur].used = false;
	zassert_equal(eq_gpair_follow(&gf, &fa.core), EQ_GPAIR_F_BACK);
	zassert_equal(gf.cur, a);
	zassert_equal(gf.proven, 0u, "never heard");
	zassert_equal(gf.guess, EQ_GPAIR_GUESS_CUR);
	zassert_true(eq_gpair_follow_use(&gf, &fa.core, (uint8_t)b));
	zassert_true(eq_gpair_follow_proven(&gf));
	zassert_equal(gf.cur, b);
}

/* The slot the front may still follow is not removed before the new grouping is made:
 * not to make room for Set Role, and not by the clean-up of a failure. */
ZTEST(eq_gpair, test_the_slot_that_may_be_followed_stays_until_the_end)
{
	for (int fails = 0; fails < 2; fails++) {
		struct eq_gpair_old first;
		struct eq_gpair_old second;
		struct eq_gpair_old third;

		before(NULL);
		group(&first, NULL);
		regroup(&second, &first, false, EQ_GPAIR_GROUPED);
		eq_gpair_kept(&gp);
		eq_gpair_wipe(&gp);
		zassert_equal(flash_n, 1u);
		air(70000, false);
		riders(1);
		zassert_ok(radiant_act_open_window(&fa.core, now, RADIANT_ACT_WINDOW_APP,
						   RADIANT_ACT_LOCAL));
		zassert_ok(rear_button(&gp, &second));
		eq_gpair_keep(&gp, first.slot);
		if (fails != 0) {
			deaf_steps = T_BIT(T_STEP_RC_NEW);
		}
		for (int i = 0; i < 20000 && eq_gpair_running(&gp); i++) {
			air(SLOT_MS, false);
			(void)follow();
		}
		zassert_equal(gp.state, fails != 0 ? EQ_GPAIR_FAILED : EQ_GPAIR_GROUPED);
		if (fails != 0) {
			(void)clean_done();
			zassert_not_null(slot_at(&fa, first.slot), "cleaned up");
			continue;
		}
		zassert_not_null(slot_at(&fa, first.slot), "made room");
		zassert_true(eq_gpair_result(&gp, &third));
		stored();
		zassert_is_null(slot_at(&fa, first.slot), "no use any more");
	}
}

/* ── A reset of the pairings (owner ruling 114) ─────────────────────────── */

/* The rear was reset: it knows no group and no leftovers. The front still
 * follows the slot nobody has the key of, until the rider groups again: then it
 * follows the new one. Each reset leaves one slot at the front, and the front's
 * own reset takes them all. */
ZTEST(eq_gpair, test_regroup_after_a_rear_reset)
{
	struct eq_gpair_old rec;
	uint8_t was;

	group(&rec, NULL);
	zassert_true(link_works(&rec, 5000));
	for (uint8_t i = 1; i <= 3u; i++) {
		was = rec.slot;
		zassert_ok(radiant_act_forget_all(&rear.core, now, false));
		memset(&gp, 0, sizeof(gp));
		memset(&rec, 0, sizeof(rec));
		memset(flash_left, 0, sizeof(flash_left));
		flash_n = 0;
		air(3000, false);
		zassert_equal(follow(), was, "nothing else to follow");
		group(&rec, NULL);
		zassert_not_equal(rec.slot, was);
		zassert_equal(follow(), rec.slot, "reset %u: the live rear", i);
		zassert_true(link_works(&rec, 5000), "reset %u", i);
		zassert_equal(radiant_act_used_slots(&fa.core), i + 1u);
	}
	zassert_ok(radiant_act_forget_all(&fa.core, now, false));
	eq_gpair_follow_init(&gf);
	zassert_equal(radiant_act_used_slots(&fa.core), 0);
	zassert_equal(follow(), 0xFF, "no dead rear");
	group(&rec, &rec);
	zassert_equal(follow(), rec.slot);
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
	zassert_true(link_works(&rec, 5000));
}

/* The front was reset: the rear's group is dead until the rider groups again,
 * from the record it still has, whose slot number the new one may get. */
ZTEST(eq_gpair, test_regroup_after_a_front_reset)
{
	struct eq_gpair_old first;
	struct eq_gpair_old second;

	group(&first, NULL);
	zassert_true(link_works(&first, 5000));
	zassert_ok(radiant_act_forget_all(&fa.core, now, false));
	eq_gpair_follow_init(&gf);
	zassert_false(link_works(&first, 20000), "nobody has its slot");
	zassert_equal(radiant_act_used_slots(&fa.core), 0);
	regroup(&second, &first, false, EQ_GPAIR_GROUPED);
	stored();
	zassert_equal(radiant_act_used_slots(&fa.core), 1);
	zassert_equal(follow(), second.slot);
	zassert_true(link_works(&second, 5000));
	zassert_mem_equal(slot_at(&fa, second.slot)->k_slot, second.key, 16);
}

/* A reset of either in the middle of a grouping: it fails, or never took, and the
 * next one makes one slot. */
ZTEST(eq_gpair, test_reset_while_grouping)
{
	for (int64_t at = 100; at <= 4100; at += 200) {
		for (int side = 0; side < 2; side++) {
			struct eq_gpair_old rec;

			before(NULL);
			zassert_ok(radiant_act_open_window(&fa.core, now,
							   RADIANT_ACT_WINDOW_APP,
							   RADIANT_ACT_LOCAL));
			zassert_ok(rear_button(&gp, NULL));
			air(at, false);
			if (side == 0) {
				memset(&gp, 0, sizeof(gp));
				flash_n = 0;
			} else {
				zassert_ok(radiant_act_forget_all(&fa.core, now, false));
				eq_gpair_follow_init(&gf);
				until_done(90000, false);
				eq_gpair_kept(&gp);
				eq_gpair_wipe(&gp);
			}
			air(30000, false);      /* a slot never confirmed goes */
			group(&rec, NULL);
			zassert_equal(follow(), rec.slot, "side %d at %d", side, (int)at);
			zassert_true(link_works(&rec, 5000), "side %d at %d", side, (int)at);
			zassert_true(radiant_act_used_slots(&fa.core) <= (side == 0 ? 2 : 1));
		}
	}
}
