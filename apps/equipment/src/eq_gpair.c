/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_gpair.c - grouping a rear and a front gear changer by their buttons,
 * the rear as the pairer (eq_gpair.h).
 *
 * Provenance: this project's own specification (docs/radiant-shifting.md
 * 3.6.1 and 4; docs/radiant-actuator.md 8, 12.9, 15.1 and 28.1). No ANT+
 * document was read for it.
 */
#include <errno.h>
#include <string.h>

#include <radiant/radiant_act_shifting.h>
#include <radiant/radiant_profile_actuator.h>
#include <radiant/radiant_sec.h>

#include "eq_gpair.h"

enum step {
	STEP_RC_NEW = 0,        /* Request Control: confirms the slot */
	STEP_RC_OLD,            /* for want of room: the old slot still
				 * answers its key */
	STEP_LEND_OLD,          /* it takes the app's place in the table: its role
				 * is configuration app, set from the new slot */
	STEP_SET_ROLE,          /* the new slot becomes the coordinator */
	STEP_REMOVE_SELF,       /* failed: the new slot removes itself */
	STEP_RC_SELF,           /* the same after a restart of the front: the
				 * slot has no session yet */
	STEP_RC_LEFT,           /* a leftover still answers its key */
	STEP_REMOVE_LEFT,       /* it removes itself */
	STEP_DONE,
};

static bool running(const struct eq_gpair *g)
{
	return g->state == EQ_GPAIR_SEARCHING ||
	       g->state == EQ_GPAIR_EXCHANGING || g->state == EQ_GPAIR_JOINING;
}

void eq_gpair_wipe(struct eq_gpair *g)
{
	radiant_sec_wipe(&g->pairer, sizeof(g->pairer));
	if (g->ctl_on) {
		radiant_act_ctl_destroy(&g->ctl);
	}
	if (g->old_on) {
		radiant_act_ctl_destroy(&g->old);
	}
	radiant_sec_wipe(&g->old_rec, sizeof(g->old_rec));
	radiant_sec_wipe(g->resend_burst, sizeof(g->resend_burst));
	radiant_sec_wipe(g->left, sizeof(g->left));
	g->n_left = 0;
	g->left_new = false;
	g->cleaning = false;
	g->pairing = false;
	g->ctl_on = false;
	g->old_on = false;
	g->resend = false;
	g->away = false;
	g->at_once = false;
	g->rooming = false;
}

static struct radiant_act_ctl *step_ctl(struct eq_gpair *g);
static void next_step(struct eq_gpair *g, uint8_t step);
static void old_resend(void *user, const uint8_t burst[24], uint32_t counter);

/* ── The leftovers (owner ruling 100) ───────────────────────────────────── */

static void left_drop(struct eq_gpair_old *left, uint8_t *n, uint8_t i)
{
	memmove(&left[i], &left[i + 1u], sizeof(left[0]) * (*n - i - 1u));
	(*n)--;
	radiant_sec_wipe(&left[*n], sizeof(left[0]));
}

static uint8_t left_put(struct eq_gpair_old *left, uint8_t n, uint8_t room,
			const struct eq_gpair_old *rec)
{
	/* a front has one pairing in a slot: the older one is gone */
	for (uint8_t i = 0; i < n; i++) {
		if (left[i].devnum == rec->devnum && left[i].slot == rec->slot) {
			left_drop(left, &n, i);
			break;
		}
	}
	if (n >= room) {
		left_drop(left, &n, 0);
	}
	left[n] = *rec;
	return (uint8_t)(n + 1u);
}

uint8_t eq_gpair_left_put(struct eq_gpair_old *left, uint8_t n,
			  const struct eq_gpair_old *rec)
{
	return left_put(left, n, EQ_GPAIR_LEFT_MAX, rec);
}

/* The newest EQ_GPAIR_LEFT_MAX of them. */
static int left_store(struct eq_gpair *g)
{
	uint8_t old = g->n_left > EQ_GPAIR_LEFT_MAX
			      ? (uint8_t)(g->n_left - EQ_GPAIR_LEFT_MAX)
			      : 0u;

	return g->persist_left == NULL
		       ? 0
		       : g->persist_left(g->left_user, &g->left[old],
					 (uint8_t)(g->n_left - old));
}

void eq_gpair_leftovers(struct eq_gpair *g, const struct eq_gpair_old *left,
			uint8_t n, eq_gpair_persist_left_t persist, void *user)
{
	g->persist_left = persist;
	g->left_user = user;
	for (uint8_t i = 0; i < n && i < EQ_GPAIR_LEFT_MAX; i++) {
		if (g->have_old && left[i].devnum == g->old_rec.devnum &&
		    left[i].slot == g->old_rec.slot &&
		    memcmp(left[i].key, g->old_rec.key, sizeof(left[i].key)) == 0) {
			continue;
		}
		g->left[g->n_left++] = left[i];
	}
}

void eq_gpair_keep(struct eq_gpair *g, uint8_t slot)
{
	g->keep = slot;
	g->keep_dn = g->have_old && slot != 0xFFu ? g->old_rec.devnum : 0u;
}

void eq_gpair_kept(struct eq_gpair *g)
{
	if (g->left_new) {
		g->left_new = false;
		left_drop(g->left, &g->n_left, (uint8_t)(g->n_left - 1u));
		(void)left_store(g);
	}
}

/* The grouping is made, and the one it replaced may still hold its slot, at
 * this front or another (ruling 102). Put before the new slot, which stays
 * the last one until the caller has stored the grouping. */
static void old_remember(struct eq_gpair *g)
{
	struct eq_gpair_old mine;

	if (!g->have_old ||
	    (g->old_rec.devnum == g->ctl.devnum &&
	     g->old_rec.slot == g->ctl.slot)) {
		return;         /* the last: the front gave that slot anew */
	}
	if (g->left_new) {
		mine = g->left[g->n_left - 1u];
		g->n_left--;
	}
	g->n_left = left_put(g->left, g->n_left, EQ_GPAIR_LEFT_RAM,
			     &g->old_rec);
	if (g->left_new) {
		g->n_left = left_put(g->left, g->n_left, EQ_GPAIR_LEFT_RAM,
				     &mine);
		radiant_sec_wipe(&mine, sizeof(mine));
	}
	g->old_kept = true;
	(void)left_store(g);
}

/* The new slot's counter block, before its first counter: the front may hold
 * a confirmed slot from here on, whatever happens to this side. Never
 * refused: a store that fails costs the record, not the grouping. */
static int new_persist(void *user, uint32_t end)
{
	struct eq_gpair *g = user;
	struct eq_gpair_old rec = {
		.devnum = g->ctl.devnum, .slot = g->ctl.slot, .end = end,
	};

	memcpy(rec.key, g->ctl.k_slot, sizeof(rec.key));
	/* put last: left_i, an older one's place, stays right */
	g->n_left = left_put(g->left, g->n_left, EQ_GPAIR_LEFT_RAM, &rec);
	g->left_new = true;
	(void)left_store(g);
	radiant_sec_wipe(&rec, sizeof(rec));
	return 0;
}

/* The next counters of the leftover being removed: none is used that a power
 * loss would make it use again. */
static int left_persist(void *user, uint32_t end)
{
	struct eq_gpair *g = user;

	if (g->left_i >= g->n_left) {
		return 0;
	}
	g->left[g->left_i].end = end;
	return left_store(g);
}

static void side_end(struct eq_gpair *g)
{
	if (g->old_on) {
		radiant_act_ctl_destroy(&g->old);
		g->old_on = false;
	}
}

static void side_start(struct eq_gpair *g, const struct eq_gpair_old *rec,
		       int (*persist)(void *user, uint32_t end))
{
	const struct radiant_act_ctl_io io = {
		.user = g, .persist = persist, .send = old_resend,
	};

	side_end(g);
	radiant_act_ctl_init(&g->old, rec->key, rec->slot,
			     RADIANT_ACT_SHIFTING_DEVICE_TYPE, rec->devnum,
			     rec->end, &io);
	g->old_on = true;
	if (g->have_session) {
		(void)radiant_act_ctl_set_session(&g->old, g->session_id);
	}
}

/* The keys that are over; the pairer keeps who the front is. */
static void wipe_exchange(struct eq_gpair *g)
{
	radiant_sec_wipe(g->pairer.scalar, sizeof(g->pairer.scalar));
	radiant_sec_wipe(g->pairer.k_slot, sizeof(g->pairer.k_slot));
	radiant_sec_wipe(&g->pairer.root, sizeof(g->pairer.root));
	radiant_sec_wipe(g->pairer.root_chunks, sizeof(g->pairer.root_chunks));
	radiant_sec_wipe(&g->old_rec, sizeof(g->old_rec));
}

static void clean_begin(struct eq_gpair *g)
{
	g->cleaning = true;
	g->clean_timed = false;
	g->self_asked = false;
	g->left_i = 0;
}

static void clean_end(struct eq_gpair *g)
{
	g->n_kept = g->n_left < EQ_GPAIR_LEFT_MAX ? g->n_left : EQ_GPAIR_LEFT_MAX;
	eq_gpair_wipe(g);
}

/* The slot the front may still follow: it goes when the new grouping is made. */
static bool kept(const struct eq_gpair *g, const struct eq_gpair_old *l)
{
	return g->state != EQ_GPAIR_GROUPED && g->keep_dn != 0u &&
	       l->devnum == g->keep_dn && l->slot == g->keep;
}

/* The next older leftover of this front, from left_i; false: none. */
static bool left_find(struct eq_gpair *g)
{
	uint8_t n = g->n_left - (g->left_new ? 1u : 0u);

	while (g->left_i < n && (g->left[g->left_i].devnum != g->pairer.devnum ||
				 kept(g, &g->left[g->left_i]))) {
		g->left_i++;
	}
	return g->left_i < n;
}

static int old_persist(void *user, uint32_t end);
static void finish(struct eq_gpair *g, enum eq_gpair_state st);

/* The old grouping is with the front of the new one. */
static bool old_here(const struct eq_gpair *g)
{
	return g->have_old && g->old_rec.devnum == g->ctl.devnum;
}

/* Set Role needs room, and no leftover is left to go. What is short is the place
 * kept for an app (12.20), and the old grouping's slot can be that app: it keeps
 * its place and its key, and has its role back when the new grouping fails. Only
 * when it answers its key. */
static void room_old(struct eq_gpair *g)
{
	if (g->fit < 2u && old_here(g) && g->old_rec.slot != g->ctl.slot) {
		g->fit = 2u;
		side_start(g, &g->old_rec, old_persist);
		next_step(g, STEP_RC_OLD);
	} else {
		finish(g, EQ_GPAIR_TABLE_FULL);
	}
}

/* Remove the next leftover; after the last one the clean-up ends, or Set Role
 * goes again with the room they made. */
static void left_next(struct eq_gpair *g)
{
	if (left_find(g)) {
		side_start(g, &g->left[g->left_i], left_persist);
		next_step(g, STEP_RC_LEFT);
	} else if (g->rooming) {
		side_end(g);
		g->rooming = false;     /* the next frame 0 says whether it helped */
	} else if (g->cleaning) {
		clean_end(g);
	} else if (g->n_removed != g->fit_n) {
		side_end(g);
		next_step(g, STEP_SET_ROLE);
	} else {
		room_old(g);
	}
}

/* The front checks the room it keeps (12.20): this slot would take its app's. */
static void make_room(struct eq_gpair *g)
{
	if (g->fit == 0u) {
		g->fit = 1u;
		g->fit_n = g->n_removed;
		g->left_i = 0;
		left_next(g);
	} else {
		room_old(g);
	}
}

/* The slot a removal step was about: gone, or kept for the next time. */
static void left_done(struct eq_gpair *g, bool gone)
{
	bool self = g->step == STEP_REMOVE_SELF || g->step == STEP_RC_SELF;

	if (gone) {
		left_drop(g->left, &g->n_left,
			  self ? (uint8_t)(g->n_left - 1u) : g->left_i);
		if (self) {
			g->left_new = false;
		}
		g->n_removed++;
		(void)left_store(g);
	} else if (!self) {
		g->left_i++;
	}
	left_next(g);
}

static void finish(struct eq_gpair *g, enum eq_gpair_state st)
{
	g->state = st;
	g->pairing = false;
	g->rooming = false;
	if (st == EQ_GPAIR_GROUPED || st == EQ_GPAIR_UNCONFIRMED) {
		old_remember(g);
		return;
	}
	/* the old slot is not touched again: the caller's link goes on on it */
	side_end(g);
	g->left_i = 0;
	if (!g->pairer.have_devnum || (!g->left_new && !left_find(g))) {
		eq_gpair_wipe(g);
		return;
	}
	wipe_exchange(g);
	clean_begin(g);
	if (g->left_new) {
		next_step(g, STEP_REMOVE_SELF);
	} else {
		left_next(g);
	}
}

uint8_t eq_gpair_prev_slot(const struct eq_gpair *g)
{
	return g->state == EQ_GPAIR_UNCONFIRMED && g->old_kept && old_here(g)
		       ? g->old_rec.slot
		       : 0xFFu;
}

bool eq_gpair_after(struct eq_gpair *g)
{
	bool clean = g->state == EQ_GPAIR_GROUPED && !g->left_new;

	if (!eq_gpair_finished(g)) {
		return false;
	}
#if defined(CONFIG_EQUIPMENT_SHIFTING_PAIR_TEST)
	clean = clean && (g->test & EQ_GPAIR_TEST_OLD) == 0u;
#endif
	g->left_i = 0;
	if (!clean || !left_find(g)) {
		eq_gpair_wipe(g);
		return false;
	}
	wipe_exchange(g);
	radiant_act_ctl_destroy(&g->ctl);
	g->ctl_on = false;
	g->at_once = true;
	clean_begin(g);
	left_next(g);
	return true;
}

/* Frame 0 of the window wanted came, and slots of this rear that are no longer used
 * are in the way: there is no room, or the list of them is full, and the slot now
 * replaced would push out the oldest, which nobody could remove then. True: the page
 * is not the pairer's. */
static bool room_begin(struct eq_gpair *g, int64_t now, const uint8_t page[8])
{
	struct radiant_act_pair_decoded fr;

	if (g->pairer.state != RADIANT_ACT_PAIRER_MATCHING ||
	    page[0] != RADIANT_ACT_PAGE_PAIRING) {
		return false;
	}
	radiant_act_pair_decode(page, &fr);
	if (g->room_tried) {
		/* the front built this one before the slot went: a later one
		 * says the room there is */
		return fr.frame == RADIANT_ACT_PF_BEACON && fr.beacon.room == 0u &&
		       now - g->room_t < EQ_GPAIR_ROOM_STALE_MS;
	}
	if (fr.frame != RADIANT_ACT_PF_BEACON ||
	    (fr.beacon.room != 0u && g->n_left < EQ_GPAIR_LEFT_MAX) ||
	    fr.beacon.window != g->pairer.window || fr.beacon.kind != g->pairer.kind) {
		return false;
	}
	g->room_tried = true;
	g->rooming = true;
	g->room_t = now;
	g->left_i = 0;
	if (!left_find(g)) {
		g->rooming = false;
		return false;
	}
	left_next(g);
	return true;
}

bool eq_gpair_release(struct eq_gpair *g, uint16_t devnum,
		      const struct eq_gpair_old *cur,
		      const struct eq_gpair_old *left, uint8_t n,
		      eq_gpair_persist_left_t persist, void *user)
{
	enum eq_gpair_state st = g->state;

	if (eq_gpair_active(g) || eq_gpair_finished(g)) {
		return false;
	}
	eq_gpair_wipe(g);
	memset(g, 0, sizeof(*g));
	g->state = st;
	if (cur != NULL) {
		g->have_old = true;
		g->old_rec = *cur;
	}
	eq_gpair_leftovers(g, left, n, persist, user);
	g->have_old = false;
	radiant_sec_wipe(&g->old_rec, sizeof(g->old_rec));
	g->pairer.devnum = devnum;
	g->pairer.have_devnum = true;
	g->away = true;
	if (!left_find(g)) {
		clean_end(g);
		return false;
	}
	clean_begin(g);
	left_next(g);
	return true;
}

void eq_gpair_linked(struct eq_gpair *g, int64_t now, uint32_t session_id)
{
	if (!g->away) {
		return;
	}
	g->away_heard = true;
	g->linked = true;
	g->clean_timed = true;
	g->clean_t0 = now;
	g->heard_t = now;
	g->have_session = true;
	g->session_id = session_id;
	if (g->old_on) {
		(void)radiant_act_ctl_set_session(&g->old, session_id);
	}
}

uint16_t eq_gpair_target(const struct eq_gpair *g)
{
	return g->away ? g->pairer.devnum : 0u;
}

bool eq_gpair_left_take(struct eq_gpair_old *left, uint8_t *n, uint16_t devnum,
			uint8_t slot, struct eq_gpair_old *out)
{
	for (uint8_t i = *n; i-- > 0u;) {
		if (left[i].devnum == devnum &&
		    (slot == 0xFFu || left[i].slot == slot)) {
			*out = left[i];
			left_drop(left, n, i);
			return true;
		}
	}
	return false;
}

void eq_gpair_cancel(struct eq_gpair *g)
{
	if (eq_gpair_finished(g)) {
		return;         /* too late: the front follows the new slot */
	}
	if (running(g)) {
		finish(g, EQ_GPAIR_FAILED);
	} else if (g->cleaning) {
		clean_end(g);
	} else {
		eq_gpair_wipe(g);
	}
}

/* A step the controller rebuilt after *rejected: stale session* goes out
 * as it gave it, under its new counter. */
static void resend(struct eq_gpair *g, const struct radiant_act_ctl *from,
		   const uint8_t burst[24], uint32_t counter)
{
	/* only the step out, on the controller it went on: not a command of a
	 * step before it, held until now */
	if (!g->step_out || step_ctl(g) != from ||
	    from->resend_from != g->step_counter) {
		return;
	}
	memcpy(g->resend_burst, burst, 24);
	g->resend = true;
	g->step_counter = counter;
}

static void ctl_resend(void *user, const uint8_t burst[24], uint32_t counter)
{
	struct eq_gpair *g = user;

	resend(g, &g->ctl, burst, counter);
}

static void old_resend(void *user, const uint8_t burst[24], uint32_t counter)
{
	struct eq_gpair *g = user;

	resend(g, &g->old, burst, counter);
}

static int old_persist(void *user, uint32_t end)
{
	struct eq_gpair *g = user;
	int rc = g->persist_old != NULL ? g->persist_old(g->persist_user, end)
					: 0;

	if (rc == 0) {
		g->old_rec.end = end;   /* what a leftover of it starts from */
	}
	return rc;
}

int eq_gpair_start(struct eq_gpair *g, int64_t now, const uint8_t scalar[32],
		   uint8_t activity, const struct eq_gpair_old *old,
		   int (*persist_old)(void *user, uint32_t end),
		   void *persist_user)
{
	int rc;

	eq_gpair_wipe(g);
	memset(g, 0, sizeof(*g));
	if (activity != RADIANT_ACT_STATIONARY) {
		/* 12.9: unknown counts as active; pairing is configuration */
		g->state = EQ_GPAIR_RIDING;
		return -EBUSY;
	}
	rc = radiant_act_pairer_init(&g->pairer, now, RADIANT_ACT_WINDOW_APP,
				     RADIANT_ACT_KIND_GEAR_CHANGER, scalar,
				     NULL, NULL);
	if (rc != 0) {
		g->state = EQ_GPAIR_FAILED;
		eq_gpair_wipe(g);
		return rc;
	}
	if (old != NULL) {
		g->have_old = true;
		g->old_rec = *old;
		g->persist_old = persist_old;
		g->persist_user = persist_user;
	}
	g->pairing = true;
	g->t0 = now;
	g->state = EQ_GPAIR_SEARCHING;
	return 0;
}

bool eq_gpair_candidate(struct eq_gpair *g, int64_t now, uint16_t devnum)
{
	if (!eq_gpair_active(g)) {
		return false;
	}
	if (g->pairer.have_devnum) {
		/* the search found its master again after losing it */
		return devnum == g->pairer.devnum;
	}
	if (!g->pairing || !radiant_act_pairer_candidate(&g->pairer, now,
							 devnum)) {
		return false;
	}
	g->have_session = false;
	return true;
}

bool eq_gpair_searching(const struct eq_gpair *g)
{
	return g->pairing &&
	       g->pairer.state == RADIANT_ACT_PAIRER_SEARCHING;
}

uint8_t eq_gpair_excluded(const struct eq_gpair *g, const uint16_t **list)
{
	*list = g->pairer.exclude;
	return g->pairer.n_exclude;
}

uint8_t eq_gpair_excluded_radio(const struct eq_gpair *g,
				const uint16_t **list)
{
	uint8_t n = g->pairer.n_exclude;

	/* the pairer appends, and drops the oldest when full: the most
	 * recent are the last */
	if (n > EQ_ID_LIST_MAX) {
		*list = &g->pairer.exclude[n - EQ_ID_LIST_MAX];
		return EQ_ID_LIST_MAX;
	}
	*list = g->pairer.exclude;
	return n;
}

/* The pairer reached CONFIRMING: the slot is pending at the front, and the
 * join starts on it. */
static void join_start(struct eq_gpair *g)
{
	const struct radiant_act_ctl_io io = {
		.user = g, .persist = new_persist, .send = ctl_resend,
	};

	radiant_act_ctl_init(&g->ctl, g->pairer.k_slot, g->pairer.slot,
			     RADIANT_ACT_SHIFTING_DEVICE_TYPE, g->pairer.devnum,
			     0u, &io);
	g->ctl_on = true;
	if (g->have_session) {
		(void)radiant_act_ctl_set_session(&g->ctl, g->session_id);
	}
	next_step(g, STEP_RC_NEW);
	g->state = EQ_GPAIR_JOINING;
}

static void pairer_moved(struct eq_gpair *g, enum radiant_act_pair_state st,
			 enum eq_gpair_state before)
{
	switch (st) {
	case RADIANT_ACT_PAIRER_SEARCHING:
	case RADIANT_ACT_PAIRER_MATCHING:
		g->state = EQ_GPAIR_SEARCHING;
		break;
	case RADIANT_ACT_PAIRER_KEYS:
	case RADIANT_ACT_PAIRER_SENDING:
	case RADIANT_ACT_PAIRER_RESULT:
		g->state = EQ_GPAIR_EXCHANGING;
		break;
	case RADIANT_ACT_PAIRER_CONFIRMING:
		if (!g->ctl_on) {
			join_start(g);
		}
		break;
	case RADIANT_ACT_PAIRER_JOINED:
		break;
	case RADIANT_ACT_PAIRER_TABLE_FULL:
		finish(g, EQ_GPAIR_TABLE_FULL);
		break;
	case RADIANT_ACT_PAIRER_FAILED:
	default:
		/* 30 s with no window that matched: nothing was exchanged */
		finish(g, before == EQ_GPAIR_SEARCHING ? EQ_GPAIR_NO_WINDOW
						       : EQ_GPAIR_FAILED);
		break;
	}
}

static void next_step(struct eq_gpair *g, uint8_t step)
{
	g->step = step;
	g->step_out = false;
	g->step_now = false;
	g->unacked = false;
	g->step_tries = 0;
	g->step_procs = 0;
	g->resend = false;
	g->step_t0 = 0;
	g->step_acks = 0;
	g->out_step = false;
	if (step == STEP_DONE) {
		side_end(g);
		finish(g, EQ_GPAIR_GROUPED);
	}
}

/* Remove Controller of a slot by itself was answered. */
static void removal_answered(struct eq_gpair *g, uint8_t state, uint8_t reason)
{
	if (g->step == STEP_REMOVE_SELF && !g->self_asked &&
	    state == RADIANT_ACT_REJECTED &&
	    reason == RADIANT_ACT_R_STALE_SESSION) {
		g->self_asked = true;
		next_step(g, STEP_RC_SELF);
		return;
	}
	/* *not permitted*: a slot may always remove itself, except while it is
	 * pending, and the front frees a pending one */
	left_done(g, state == RADIANT_ACT_COMPLETED ||
			     (state == RADIANT_ACT_REJECTED &&
			      reason == RADIANT_ACT_R_NOT_PERMITTED));
}

/* A verified answer to the step out. */
static void step_answered(struct eq_gpair *g, uint8_t state, uint8_t reason)
{
	bool ok = state == RADIANT_ACT_COMPLETED;

	switch (g->step) {
	case STEP_RC_NEW:
		/* a verified answer confirms the slot whatever it says
		 * (28.1.6); the grouping itself needs it completed */
		radiant_act_pairer_answered(&g->pairer, ok);
		g->rc_done = ok;
		g->rc_session = g->ctl.session_id;
#if defined(CONFIG_EQUIPMENT_SHIFTING_PAIR_TEST)
		ok = ok && (g->test & EQ_GPAIR_TEST_FAIL) == 0u;
#endif
		if (!ok) {
			finish(g, EQ_GPAIR_FAILED);
		} else {
			next_step(g, STEP_SET_ROLE);
		}
		break;
	case STEP_RC_OLD:
		if (ok) {
			/* stored first: a restart from here on finds the
			 * slot that has to get its role back */
			if (g->lend != NULL && g->lend(g->persist_user) != 0) {
				finish(g, EQ_GPAIR_TABLE_FULL);
				break;
			}
			g->old_lent = true;
			next_step(g, STEP_LEND_OLD);
		} else {
			finish(g, EQ_GPAIR_TABLE_FULL); /* it stays */
		}
		break;
	case STEP_LEND_OLD:
		if (ok) {
			next_step(g, STEP_SET_ROLE);
		} else {
			finish(g, EQ_GPAIR_TABLE_FULL);
		}
		break;
	case STEP_SET_ROLE:
		/* *not permitted* to a later procedure: an earlier one ran and
		 * its answer was lost (as eq_fwd.c role_held()). Not to a
		 * repeat of the first: that is the first one's own answer */
		ok = ok || (state == RADIANT_ACT_REJECTED &&
			    reason == RADIANT_ACT_R_NOT_PERMITTED &&
			    g->step_procs > 1u);
		if (state == RADIANT_ACT_REJECTED &&
		    reason == RADIANT_ACT_R_CONTROLLERS_FULL) {
			make_room(g);
		} else if (!ok) {
			finish(g, EQ_GPAIR_FAILED);
		} else {
			next_step(g, STEP_DONE);
		}
		break;
	case STEP_RC_SELF:
		next_step(g, STEP_REMOVE_SELF);
		break;
	case STEP_RC_LEFT:
		/* it answers its key: it is this rear's, whatever it says */
		next_step(g, STEP_REMOVE_LEFT);
		break;
	case STEP_REMOVE_SELF:
	case STEP_REMOVE_LEFT:
		removal_answered(g, state, reason);
		break;
	default:
		break;
	}
}

/* Not answered after its tries. */
static void step_gave_up(struct eq_gpair *g)
{
	switch (g->step) {
	case STEP_RC_OLD:
		finish(g, EQ_GPAIR_TABLE_FULL); /* the old slot stays */
		break;
	case STEP_LEND_OLD:
		/* it may have run with its answer lost: Set Role finds out.
		 * Not at a front that went quiet: it would wait for its next
		 * page, and the link gives the slot its role back */
		if (g->heard_t > g->step_t0) {
			next_step(g, STEP_SET_ROLE);
		} else {
			finish(g, EQ_GPAIR_FAILED);
		}
		break;
	case STEP_SET_ROLE:
		/* it may have run with its answer lost, and the front then
		 * follows the new slot. At the front of the old grouping, which
		 * may then no longer work, the new record is kept and
		 * confirmed when the front is back (review finding 04). At
		 * another front the old grouping works, and is kept */
		if (old_here(g)) {
			side_end(g);
			finish(g, EQ_GPAIR_UNCONFIRMED);
		} else {
			finish(g, EQ_GPAIR_FAILED);
		}
		break;
	case STEP_RC_SELF:
	case STEP_RC_LEFT:
		/* it may have run with its answers lost: when the front's radio
		 * took the tries, the removal is worth sending all the same */
		if (g->step_acks >= EQ_GPAIR_GONE_ACKS) {
			next_step(g, g->step == STEP_RC_SELF ? STEP_REMOVE_SELF
							     : STEP_REMOVE_LEFT);
		} else {
			left_done(g, false);
		}
		break;
	case STEP_REMOVE_SELF:
	case STEP_REMOVE_LEFT:
		/* silent: gone when the front's radio took the tries */
		left_done(g, !g->linked && g->step_acks >= EQ_GPAIR_GONE_ACKS);
		break;
	default:
		finish(g, EQ_GPAIR_FAILED);
		break;
	}
}

static struct radiant_act_ctl *step_ctl(struct eq_gpair *g)
{
	return g->step == STEP_RC_OLD || g->step == STEP_RC_LEFT ||
			       g->step == STEP_REMOVE_LEFT
		       ? &g->old
		       : &g->ctl;
}

void eq_gpair_hear(struct eq_gpair *g, int64_t now, uint16_t devnum,
		   const uint8_t *data, size_t len)
{
	enum eq_gpair_state before = g->state;
	uint32_t counter;

	if (!eq_gpair_active(g) || (len != 8u && len != 16u)) {
		return;
	}
	if (!g->pairer.have_devnum || devnum != g->pairer.devnum) {
		g->ignored++;
		return;
	}
	g->heard_t = now;
	if (g->away && !g->away_heard) {
		g->away_heard = true;
		g->clean_t0 = now;
	}
	if (len == 8u && data[0] == RADIANT_ACT_PAGE_DISCOVERY) {
		struct radiant_act_p48 p48;

		if (radiant_act_p48_decode(data, &p48) == 0) {
			g->have_session = true;
			g->session_id = p48.session_id;
		}
	}
	if (g->pairing && len == 8u && !g->rooming &&
	    !room_begin(g, now, data)) {
		/* any room from 1: the front checks the room it keeps on Set
		 * Controller Role (STEP_SET_ROLE); room 0 is the pairer's own
		 * table full */
		pairer_moved(g, radiant_act_pairer_hear(&g->pairer, now, devnum,
							data),
			     before);
		if (!running(g)) {
			return;
		}
	}
#if defined(CONFIG_EQUIPMENT_SHIFTING_PAIR_TEST)
	if ((g->test & EQ_GPAIR_TEST_ROLE) != 0u && running(g) &&
	    g->step == STEP_SET_ROLE && len == 16u) {
		return;
	}
#endif
	if (g->ctl_on &&
	    radiant_act_ctl_hear(&g->ctl, now, data, len, &counter) == 1 &&
	    g->step_out && step_ctl(g) == &g->ctl &&
	    counter == g->step_counter) {
		uint8_t state;
		uint8_t reason;

		if (radiant_act_ctl_result(&g->ctl, counter, &state, &reason) &&
		    radiant_act_state_terminal(state)) {
			step_answered(g, state, reason);
		}
	}
	if (g->old_on && eq_gpair_active(g) &&
	    radiant_act_ctl_hear(&g->old, now, data, len, &counter) == 1 &&
	    g->step_out && step_ctl(g) == &g->old &&
	    counter == g->step_counter) {
		uint8_t state;
		uint8_t reason;

		if (radiant_act_ctl_result(&g->old, counter, &state, &reason) &&
		    radiant_act_state_terminal(state)) {
			step_answered(g, state, reason);
		}
	}
}

static int64_t retry_ms(const struct eq_gpair *g)
{
	return g->at_once ? EQ_GPAIR_AT_ONCE_RETRY_MS : EQ_GPAIR_STEP_RETRY_MS;
}

/* The step's command body. */
static size_t step_body(const struct eq_gpair *g, uint8_t body[4])
{
	switch (g->step) {
	case STEP_RC_NEW:
	case STEP_RC_OLD:
	case STEP_RC_SELF:
	case STEP_RC_LEFT:
		body[0] = RADIANT_ACT_OP_REQUEST_CONTROL;
		body[1] = 0xFFu;        /* no control description */
		body[2] = 0xFFu;        /* battery unknown */
		body[3] = 0xFFu;
		return 4u;
	case STEP_LEND_OLD:
		body[0] = RADIANT_ACT_OP_SET_ROLE;
		body[1] = g->old_rec.slot;
		body[2] = RADIANT_ACT_ROLE_CONFIG_APP;
		return 3u;
	case STEP_SET_ROLE:
		body[0] = RADIANT_ACT_OP_SET_ROLE;
		body[1] = g->pairer.slot;
		body[2] = RADIANT_ACT_ROLE_COORDINATOR;
		return 3u;
	case STEP_REMOVE_SELF:
		body[0] = RADIANT_ACT_OP_REMOVE_CONTROLLER;
		body[1] = g->ctl.slot;
		return 2u;
	case STEP_REMOVE_LEFT:
		body[0] = RADIANT_ACT_OP_REMOVE_CONTROLLER;
		body[1] = g->old.slot;
		return 2u;
	default:
		return 0u;
	}
}

static uint8_t ask_session(struct eq_gpair *g, int64_t now, uint8_t out[24])
{
	struct radiant_act_p70 r = {
		.command_type = 1u,
		.serial = 0xFFFFu,
		.descriptor_1 = 0xFFu,
		.descriptor_2 = 0xFFu,
		.page = RADIANT_ACT_PAGE_DISCOVERY,
		.times = 2u,
	};

	if (g->asked_t != 0 && now - g->asked_t < EQ_GPAIR_ASK_MS) {
		return 0u;
	}
	if (radiant_act_p70_encode(&r, out) != 0) {
		return 0u;
	}
	g->asked_t = now;
	return 8u;
}

uint8_t eq_gpair_take(struct eq_gpair *g, int64_t now, uint8_t out[24])
{
	struct radiant_act_ctl *ctl;
	uint8_t body[4];
	size_t len;

	if (g->out || !eq_gpair_active(g)) {
		return 0u;
	}
	if (g->pairing && g->state != EQ_GPAIR_JOINING && !g->rooming) {
		if (g->pairer.state == RADIANT_ACT_PAIRER_RESULT && !g->have_session) {
			/* the join needs page 48, and the front collects for 1 s
			 * now (28.1.6): it is here when the slot is */
			len = ask_session(g, now, out);
			g->out = len != 0u;
			g->out_pair = false;
			return (uint8_t)len;
		}
		if (!radiant_act_pairer_next_reply(&g->pairer, out)) {
			return 0u;
		}
		g->out = true;
		g->out_pair = true;
		return 8u;
	}
	if (g->state != EQ_GPAIR_JOINING && !g->cleaning && !g->rooming) {
		return 0u;
	}
#if defined(CONFIG_EQUIPMENT_SHIFTING_PAIR_TEST)
	if (g->cleaning && (g->test & EQ_GPAIR_TEST_SILENT) != 0u) {
		return 0u;
	}
#endif
	ctl = step_ctl(g);
	if (g->resend) {
		memcpy(out, g->resend_burst, 24);
		g->resend = false;
		g->out = true;
		g->out_pair = false;
		g->out_step = true;
		return 24u;
	}
	if (!ctl->have_session) {
		len = ask_session(g, now, out);
		if (len != 0u) {
			g->out = true;
			g->out_pair = false;
		}
		return (uint8_t)len;
	}
	if (g->step_out) {
		if (!g->step_now &&
		    now - g->step_t < (g->unacked ? EQ_GPAIR_UNACKED_MS : retry_ms(g))) {
			return 0u;
		}
		if (g->step_tries >= EQ_GPAIR_STEP_TRIES ||
		    radiant_act_ctl_retransmit(ctl, now, g->step_counter,
					       out) != 0) {
			/* past its tries or its 2.52 s: a new procedure */
			if (g->step_tries >= EQ_GPAIR_STEP_TRIES) {
				step_gave_up(g);
				return 0u;
			}
			g->step_out = false;
		}
	}
	if (!g->step_out) {
		len = step_body(g, body);
		if (len == 0u) {
			return 0u;
		}
		if (radiant_act_ctl_command(ctl, now, body, len,
					    radiant_act_max_age_code(
						    EQ_GPAIR_STEP_MAX_AGE_MS),
					    out, &g->step_counter) != 0) {
			/* no counter: its block could not be stored */
			step_gave_up(g);
			return 0u;
		}
		if (g->step == STEP_RC_NEW) {
			radiant_act_pairer_request_sent(&g->pairer, now,
							ctl->session_id,
							g->step_counter);
		}
		g->step_out = true;
		g->step_procs++;
		if (g->step_procs == 1u) {
			g->step_t0 = now; /* a new procedure is the same step */
		}
	}
	if (!g->step_now) {
		g->step_t = now;
	}
	g->step_now = false;
	g->unacked = false;
	g->step_tries++;
	g->out = true;
	g->out_pair = false;
	g->out_step = true;
	return 24u;
}

void eq_gpair_sent(struct eq_gpair *g, int64_t now, bool ok)
{
	if (!g->out) {
		return;
	}
	g->out = false;
	if (g->out_pair && g->pairing) {
		enum eq_gpair_state before = g->state;

		radiant_act_pairer_acked(&g->pairer, now, ok);
		pairer_moved(g, g->pairer.state, before);
	}
	/* a command not acknowledged goes again at its retry time, and in the join soon:
	 * no answer to it is on its way */
	if (g->out_step) {
		g->out_step = false;
		g->step_acks += ok ? 1u : 0u;
		if (!ok && g->state == EQ_GPAIR_JOINING && g->step_out &&
		    g->step_tries != 0u) {
			g->step_tries--;
			g->unacked = true;
		}
	} else if (!ok && !g->out_pair && running(g)) {
		g->asked_t = 0;         /* page 48 was not asked for */
	}
}

void eq_gpair_refused(struct eq_gpair *g, int64_t now)
{
	bool step = g->out && g->out_step;

	eq_gpair_sent(g, now, false);
	if (step && g->step_out && (g->unacked || g->step_tries != 0u)) {
		/* never on the air: no try, and the same bytes at the next slot.
		 * The later tries keep their times */
		if (!g->unacked) {
			g->step_tries--;
		}
		g->unacked = false;
		g->step_now = true;
	}
}

enum eq_gpair_state eq_gpair_tick(struct eq_gpair *g, int64_t now)
{
	enum eq_gpair_state before = g->state;

	if (g->rooming) {
		/* the pairer's times stand still */
		g->pairer.since_ms = now;
		g->pairer.candidate_ms = now;
		g->pairer.started_ms += now - g->room_t;
		g->room_t = now;
	} else if (g->pairing && running(g)) {
		enum radiant_act_pair_state st =
			radiant_act_pairer_tick(&g->pairer, now);

		/* the join's own timers run below once it started; the
		 * pairer's 9.5 s for the first answer still holds */
		if (g->state != EQ_GPAIR_JOINING ||
		    st == RADIANT_ACT_PAIRER_FAILED) {
			pairer_moved(g, st, before);
		}
		if (g->state == EQ_GPAIR_JOINING &&
		    st == RADIANT_ACT_PAIRER_JOINED) {
			g->pairing = false;   /* no root needed: not a lever */
		}
	}
	/* by time as well as by tries: a front gone quiet sends nothing to
	 * reply to, so take() is never asked for the next try */
	if ((g->state == EQ_GPAIR_JOINING || g->cleaning || g->rooming) && g->step_out &&
	    now - g->step_t0 >= EQ_GPAIR_STEP_TRIES * retry_ms(g)) {
		step_gave_up(g);
	}
	/* the pairer has no timer while it sends page 61 (each frame waits
	 * for a reply slot): the whole action has one */
	if (running(g) && now - g->t0 >= EQ_GPAIR_ACTION_MS) {
		finish(g, g->state == EQ_GPAIR_SEARCHING ? EQ_GPAIR_NO_WINDOW
							 : EQ_GPAIR_FAILED);
	}
	if (g->cleaning) {
		bool look = g->away && !g->away_heard; /* not found yet */
		int64_t silent = g->at_once ? EQ_GPAIR_AT_ONCE_SILENT_MS
					    : EQ_GPAIR_CLEAN_SILENT_MS;

		if (!g->clean_timed) {
			g->clean_timed = true;
			g->clean_t0 = now;
			g->heard_t = now;
		}
		/* what is left stays stored for the next grouping */
		if (now - g->clean_t0 >= (look ? EQ_GPAIR_OTHER_MS
					  : g->away ? EQ_GPAIR_AFTER_MS
					  : g->at_once ? EQ_GPAIR_AT_ONCE_MS
						       : EQ_GPAIR_CLEAN_MS) ||
		    (!look && now - g->heard_t >= silent)) {
			clean_end(g);
		}
	}
	return g->state;
}

bool eq_gpair_active(const struct eq_gpair *g)
{
	return running(g) || g->cleaning;
}

bool eq_gpair_running(const struct eq_gpair *g)
{
	return running(g);
}

bool eq_gpair_old_lent(const struct eq_gpair *g)
{
	return g->old_lent;
}

bool eq_gpair_finished(const struct eq_gpair *g)
{
	return (g->state == EQ_GPAIR_GROUPED ||
		g->state == EQ_GPAIR_UNCONFIRMED) && g->ctl_on;
}

bool eq_gpair_result(const struct eq_gpair *g, struct eq_gpair_old *out)
{
	if (!eq_gpair_finished(g)) {
		return false;
	}
	out->devnum = g->ctl.devnum;
	out->slot = g->ctl.slot;
	memcpy(out->key, g->ctl.k_slot, sizeof(out->key));
	out->end = g->ctl.reserved_end;
	return true;
}

bool eq_gpair_session(const struct eq_gpair *g, uint32_t *session_id,
		      bool *controlled)
{
	if (!eq_gpair_finished(g) || !g->ctl.have_session) {
		return false;
	}
	*session_id = g->ctl.session_id;
	*controlled = g->rc_done && g->rc_session == g->ctl.session_id;
	return true;
}

const char *eq_gpair_state_name(enum eq_gpair_state s)
{
	switch (s) {
	case EQ_GPAIR_IDLE:
		return "idle";
	case EQ_GPAIR_SEARCHING:
		return "looking for the front's window";
	case EQ_GPAIR_EXCHANGING:
		return "exchanging keys";
	case EQ_GPAIR_JOINING:
		return "joining";
	case EQ_GPAIR_GROUPED:
		return "grouped";
	case EQ_GPAIR_FAILED:
		return "failed";
	case EQ_GPAIR_TABLE_FULL:
		return "table full";
	case EQ_GPAIR_NO_WINDOW:
		return "failed: no window found";
	case EQ_GPAIR_RIDING:
		return "refused: not stationary";
	case EQ_GPAIR_UNCONFIRMED:
		return "grouped, not confirmed: confirming when the front is back";
	default:
		return "?";
	}
}

/* ── The member's side ──────────────────────────────────────────────────── */

void eq_gpair_follow_init(struct eq_gpair_follow *f)
{
	memset(f, 0, sizeof(*f));
	f->cur = 0xFFu;
	f->prev = 0xFFu;
}

/* Slot `index` is a primary's, under the key with `id`. */
static bool holds(const struct radiant_act_core *c, uint16_t mask,
		  uint8_t index, uint32_t id)
{
	return index < 16u && ((mask >> index) & 1u) != 0u &&
	       c->slots[index].key_id == id;
}

/* Slot `index`, followed until now, is a configuration app's under the same key:
 * its rear groups again in a table with no room (STEP_LEND_OLD). It stays the
 * primary's until there is another, or the rear could not get its role back. */
static uint16_t lent_bit(const struct radiant_act_core *c, uint8_t index, uint32_t id)
{
	const struct radiant_act_slot *s;

	if (index >= 16u || index >= c->cfg.table_size) {
		return 0u;
	}
	s = &c->slots[index];
	return s->used && !s->pending && s->has_key && s->key_id == id &&
			       s->role == RADIANT_ACT_ROLE_CONFIG_APP &&
			       s->transport == RADIANT_ACT_TRANSPORT_RADIANT
		       ? (uint16_t)(1u << index)
		       : 0u;
}

bool eq_gpair_follow_lent(const struct eq_gpair_follow *f,
			  const struct radiant_act_core *c)
{
	return lent_bit(c, f->cur, f->cur_id) != 0u;
}

bool eq_gpair_follow_prev_lent(const struct eq_gpair_follow *f,
			       const struct radiant_act_core *c)
{
	return lent_bit(c, f->prev, f->prev_id) != 0u;
}

enum eq_gpair_followed eq_gpair_follow(struct eq_gpair_follow *f,
				       const struct radiant_act_core *c)
{
	uint16_t mask = 0;
	uint16_t fresh;
	bool lost;

	for (uint8_t i = 0; i < c->cfg.table_size && i < 16u; i++) {
		const struct radiant_act_slot *s = &c->slots[i];

		if (s->used && !s->pending && s->has_key &&
		    s->role == RADIANT_ACT_ROLE_COORDINATOR &&
		    s->transport == RADIANT_ACT_TRANSPORT_RADIANT) {
			mask |= (uint16_t)(1u << i);
		}
	}
	mask |= lent_bit(c, f->cur, f->cur_id) | lent_bit(c, f->prev, f->prev_id);
	lost = f->cur != 0xFFu && !holds(c, mask, f->cur, f->cur_id);
	fresh = mask & (uint16_t)~f->seen;
	if (lost && f->cur < 16u) {
		/* the same index under another key is a new grouping */
		fresh |= mask & (uint16_t)(1u << f->cur);
	}
	if (f->prev != 0xFFu && !holds(c, mask, f->prev, f->prev_id)) {
		f->prev = 0xFFu;
	}
	f->seen = mask;
	for (uint8_t i = 0; i < 16u; i++) {
		if (((fresh >> i) & 1u) == 0u) {
			continue;
		}
		/* rather one that worked than one nobody was heard on yet */
		if (f->cur != 0xFFu && !lost &&
		    (f->proven != 0u || f->prev == 0xFFu)) {
			f->prev = f->cur;
			f->prev_id = f->cur_id;
			f->guess = (f->guess & EQ_GPAIR_GUESS_CUR) != 0u
					   ? EQ_GPAIR_GUESS_PREV : 0u;
		}
		f->guess &= EQ_GPAIR_GUESS_PREV;
		if ((fresh & (fresh - 1u)) != 0u) {
			f->guess |= EQ_GPAIR_GUESS_CUR; /* several at once: a table
							 * from before the record */
		}
		f->cur = i;
		f->cur_id = c->slots[i].key_id;
		f->proven = 0u;
		return EQ_GPAIR_F_JOINED;
	}
	if (!lost) {
		return EQ_GPAIR_F_SAME;
	}
	if (f->guess == EQ_GPAIR_GUESS_CUR && mask != 0u) {
		f->cur = 0u;            /* one of the others, then */
		while (((mask >> f->cur) & 1u) == 0u) {
			f->cur++;
		}
		f->cur_id = c->slots[f->cur].key_id;
		return EQ_GPAIR_F_BACK;
	}
	f->guess = (f->guess & EQ_GPAIR_GUESS_PREV) != 0u ? EQ_GPAIR_GUESS_CUR : 0u;
	f->cur = f->prev;
	f->cur_id = f->prev_id;
	f->proven = f->prev != 0xFFu && f->guess == 0u ? 1u : 0u;
	f->prev = 0xFFu;
	return f->cur != 0xFFu ? EQ_GPAIR_F_BACK : EQ_GPAIR_F_NONE;
}

bool eq_gpair_follow_proven(struct eq_gpair_follow *f)
{
	if (f->cur == 0xFFu || (f->proven != 0u && f->prev == 0xFFu)) {
		return false;
	}
	f->proven = 1u;
	f->prev = 0xFFu;
	f->guess = 0u;
	return true;
}

bool eq_gpair_follow_use(struct eq_gpair_follow *f, const struct radiant_act_core *c,
			 uint8_t slot)
{
	if ((f->guess & EQ_GPAIR_GUESS_CUR) == 0u || slot == f->cur || slot >= 16u ||
	    ((f->seen >> slot) & 1u) == 0u) {
		return false;
	}
	f->cur = slot;
	f->cur_id = c->slots[slot].key_id;
	return true;
}
