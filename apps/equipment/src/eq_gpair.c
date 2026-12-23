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
	STEP_RC_OLD,            /* the old slot still answers its key */
	STEP_REMOVE_OLD,        /* Remove Controller of it, from the new slot */
	STEP_SET_ROLE,          /* the new slot becomes the coordinator */
	STEP_REMOVE_SELF,       /* Set Role refused, controllers full: the
				 * slot gives the front's app room back */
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
	g->pairing = false;
	g->ctl_on = false;
	g->old_on = false;
	g->resend = false;
}

static void finish(struct eq_gpair *g, enum eq_gpair_state st)
{
	g->state = st;
	g->pairing = false;
	if (st != EQ_GPAIR_GROUPED && st != EQ_GPAIR_UNCONFIRMED) {
		eq_gpair_wipe(g);
	}
}

void eq_gpair_cancel(struct eq_gpair *g)
{
	if (running(g)) {
		finish(g, EQ_GPAIR_FAILED);
	}
	eq_gpair_wipe(g);
}

static struct radiant_act_ctl *step_ctl(struct eq_gpair *g);

/* A step the controller rebuilt after *rejected: stale session* goes out
 * as it gave it, under its new counter. */
static void resend(struct eq_gpair *g, const struct radiant_act_ctl *from,
		   const uint8_t burst[24], uint32_t counter)
{
	/* only the step out, on the controller it went on */
	if (!g->step_out || step_ctl(g) != from) {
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

	return g->persist_old != NULL ? g->persist_old(g->persist_user, end) : 0;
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
	if (!running(g)) {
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
	const struct radiant_act_ctl_io io = { .user = g, .send = ctl_resend };

	radiant_act_ctl_init(&g->ctl, g->pairer.k_slot, g->pairer.slot,
			     RADIANT_ACT_SHIFTING_DEVICE_TYPE, g->pairer.devnum,
			     0u, &io);
	g->ctl_on = true;
	if (g->have_session) {
		(void)radiant_act_ctl_set_session(&g->ctl, g->session_id);
	}
	if (g->have_old && g->old_rec.devnum == g->pairer.devnum &&
	    g->old_rec.slot != g->pairer.slot) {
		const struct radiant_act_ctl_io oio = {
			.user = g, .persist = old_persist, .send = old_resend,
		};

		radiant_act_ctl_init(&g->old, g->old_rec.key, g->old_rec.slot,
				     RADIANT_ACT_SHIFTING_DEVICE_TYPE,
				     g->old_rec.devnum, g->old_rec.end, &oio);
		g->old_on = true;
		if (g->have_session) {
			(void)radiant_act_ctl_set_session(&g->old,
							  g->session_id);
		}
	}
	g->step = STEP_RC_NEW;
	g->step_out = false;
	g->step_tries = 0;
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
	g->step_tries = 0;
	g->resend = false;
	g->step_t0 = 0;
	if (step == STEP_DONE) {
		if (g->old_on) {
			radiant_act_ctl_destroy(&g->old);
			g->old_on = false;
		}
		finish(g, EQ_GPAIR_GROUPED);
	}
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
		if (!ok) {
			finish(g, EQ_GPAIR_FAILED);
		} else {
			next_step(g, g->old_on ? STEP_RC_OLD : STEP_SET_ROLE);
		}
		break;
	case STEP_RC_OLD:
		/* refused: not ours to remove; the grouping goes on */
		next_step(g, ok ? STEP_REMOVE_OLD : STEP_SET_ROLE);
		break;
	case STEP_REMOVE_OLD:
		g->old_removed = ok;
		g->old_gone = ok;
		next_step(g, STEP_SET_ROLE);
		break;
	case STEP_SET_ROLE:
		if (state == RADIANT_ACT_REJECTED &&
		    reason == RADIANT_ACT_R_CONTROLLERS_FULL) {
			/* the front checks the room it keeps (12.20): this
			 * slot would take its app's room */
			next_step(g, STEP_REMOVE_SELF);
		} else if (!ok) {
			finish(g, EQ_GPAIR_FAILED);
		} else {
			next_step(g, STEP_DONE);
		}
		break;
	case STEP_REMOVE_SELF:
		finish(g, EQ_GPAIR_TABLE_FULL);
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
		/* the old slot stays: an app or the hold removes it */
		next_step(g, STEP_SET_ROLE);
		break;
	case STEP_REMOVE_OLD:
		/* it may have run with its answer lost */
		g->old_gone = true;
		next_step(g, STEP_SET_ROLE);
		break;
	case STEP_SET_ROLE:
		/* it may have run with its answer lost, and the front then
		 * follows the new slot: with the old one gone, or perhaps gone,
		 * the new record is kept and confirmed when the front is back
		 * (review finding 04) */
		if (g->old_gone) {
			if (g->old_on) {
				radiant_act_ctl_destroy(&g->old);
				g->old_on = false;
			}
			finish(g, EQ_GPAIR_UNCONFIRMED);
		} else {
			finish(g, EQ_GPAIR_FAILED);
		}
		break;
	case STEP_REMOVE_SELF:
		finish(g, EQ_GPAIR_TABLE_FULL);
		break;
	default:
		finish(g, EQ_GPAIR_FAILED);
		break;
	}
}

static struct radiant_act_ctl *step_ctl(struct eq_gpair *g)
{
	return g->step == STEP_RC_OLD ? &g->old : &g->ctl;
}

void eq_gpair_hear(struct eq_gpair *g, int64_t now, uint16_t devnum,
		   const uint8_t *data, size_t len)
{
	enum eq_gpair_state before = g->state;
	uint32_t counter;

	if (!running(g) || (len != 8u && len != 16u)) {
		return;
	}
	if (!g->pairer.have_devnum || devnum != g->pairer.devnum) {
		g->ignored++;
		return;
	}
	if (len == 8u && data[0] == RADIANT_ACT_PAGE_DISCOVERY) {
		struct radiant_act_p48 p48;

		if (radiant_act_p48_decode(data, &p48) == 0) {
			g->have_session = true;
			g->session_id = p48.session_id;
		}
	}
	if (g->pairing && len == 8u) {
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
	if (g->old_on && running(g) &&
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

/* The step's command body. */
static size_t step_body(const struct eq_gpair *g, uint8_t body[4])
{
	switch (g->step) {
	case STEP_RC_NEW:
	case STEP_RC_OLD:
		body[0] = RADIANT_ACT_OP_REQUEST_CONTROL;
		body[1] = 0xFFu;        /* no control description */
		body[2] = 0xFFu;        /* battery unknown */
		body[3] = 0xFFu;
		return 4u;
	case STEP_REMOVE_OLD:
		body[0] = RADIANT_ACT_OP_REMOVE_CONTROLLER;
		body[1] = g->old_rec.slot;
		return 2u;
	case STEP_SET_ROLE:
		body[0] = RADIANT_ACT_OP_SET_ROLE;
		body[1] = g->pairer.slot;
		body[2] = RADIANT_ACT_ROLE_COORDINATOR;
		return 3u;
	case STEP_REMOVE_SELF:
		body[0] = RADIANT_ACT_OP_REMOVE_CONTROLLER;
		body[1] = g->pairer.slot;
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

	if (g->out || !running(g)) {
		return 0u;
	}
	if (g->pairing && g->state != EQ_GPAIR_JOINING) {
		if (!radiant_act_pairer_next_reply(&g->pairer, out)) {
			return 0u;
		}
		g->out = true;
		g->out_pair = true;
		return 8u;
	}
	if (g->state != EQ_GPAIR_JOINING) {
		return 0u;
	}
	ctl = step_ctl(g);
	if (g->resend) {
		memcpy(out, g->resend_burst, 24);
		g->resend = false;
		g->out = true;
		g->out_pair = false;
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
		if (now - g->step_t < EQ_GPAIR_STEP_RETRY_MS) {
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
		if (len == 0u ||
		    radiant_act_ctl_command(ctl, now, body, len,
					    radiant_act_max_age_code(
						    EQ_GPAIR_STEP_MAX_AGE_MS),
					    out, &g->step_counter) != 0) {
			return 0u;
		}
		if (g->step == STEP_RC_NEW) {
			radiant_act_pairer_request_sent(&g->pairer, now,
							ctl->session_id,
							g->step_counter);
		}
		g->step_out = true;
		if (g->step_tries == 0u) {
			g->step_t0 = now; /* a new procedure is the same step */
		}
	}
	g->step_t = now;
	g->step_tries++;
	g->out = true;
	g->out_pair = false;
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
	/* a command not acknowledged goes again at its retry time */
}

enum eq_gpair_state eq_gpair_tick(struct eq_gpair *g, int64_t now)
{
	enum eq_gpair_state before = g->state;

	if (g->pairing && running(g)) {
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
	if (g->state == EQ_GPAIR_JOINING && g->step_out &&
	    now - g->step_t0 >= (int64_t)EQ_GPAIR_STEP_TRIES *
				       EQ_GPAIR_STEP_RETRY_MS) {
		step_gave_up(g);
	}
	/* the pairer has no timer while it sends page 61 (each frame waits
	 * for a reply slot): the whole action has one */
	if (running(g) && now - g->t0 >= EQ_GPAIR_ACTION_MS) {
		finish(g, g->state == EQ_GPAIR_SEARCHING ? EQ_GPAIR_NO_WINDOW
							 : EQ_GPAIR_FAILED);
	}
	return g->state;
}

bool eq_gpair_active(const struct eq_gpair *g)
{
	return running(g);
}

bool eq_gpair_old_gone(const struct eq_gpair *g)
{
	return g->old_gone;
}

bool eq_gpair_result(const struct eq_gpair *g, struct eq_gpair_old *out)
{
	if ((g->state != EQ_GPAIR_GROUPED &&
	     g->state != EQ_GPAIR_UNCONFIRMED) || !g->ctl_on) {
		return false;
	}
	out->devnum = g->ctl.devnum;
	out->slot = g->ctl.slot;
	memcpy(out->key, g->ctl.k_slot, sizeof(out->key));
	out->end = g->ctl.reserved_end;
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

uint8_t eq_gpair_follow(uint16_t *seen, const struct radiant_act_core *c,
			uint8_t current)
{
	uint16_t mask = 0;
	uint16_t fresh;

	for (uint8_t i = 0; i < c->cfg.table_size && i < 16u; i++) {
		const struct radiant_act_slot *s = &c->slots[i];

		if (s->used && !s->pending && s->has_key &&
		    s->role == RADIANT_ACT_ROLE_COORDINATOR &&
		    s->transport == RADIANT_ACT_TRANSPORT_RADIANT) {
			mask |= (uint16_t)(1u << i);
		}
	}
	fresh = mask & (uint16_t)~*seen;
	*seen = mask;
	for (uint8_t i = 0; i < 16u; i++) {
		if (((fresh >> i) & 1u) != 0u) {
			return c->slots[i].index;
		}
	}
	if (current < 16u && ((mask >> current) & 1u) != 0u) {
		return current;
	}
	for (uint8_t i = 0; i < 16u; i++) {
		if (((mask >> i) & 1u) != 0u) {
			return c->slots[i].index;
		}
	}
	return 0xFFu;
}
