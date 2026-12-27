/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_fwd.c - a primary's forwarding link over RadiANT, both ends (eq_fwd.h).
 *
 * Provenance: this project's own specification (docs/radiant-shifting.md
 * 3.6, 5.1, 9; docs/radiant-actuator.md 12.10, 13.1, 14). No ANT+ document
 * was read for it.
 */
#include <errno.h>
#include <string.h>

#include <radiant/radiant_act_auth.h>
#include <radiant/radiant_profile_actuator.h>

#include "eq_fwd.h"

/* ── The primary ────────────────────────────────────────────────────────── */

static struct eq_fwd_item *item_of(struct eq_fwd_primary *p,
				   uint32_t counter);
static struct eq_fwd_item *item_free(struct eq_fwd_primary *p);

static int io_persist(void *user, uint32_t end)
{
	struct eq_fwd_primary *p = user;

	return p->persist != NULL ? p->persist(p->persist_user, end) : 0;
}

/* A command answered *rejected: stale session*, rebuilt for the new
 * session by the controller: it goes out in the next slot. */
static void io_send(void *user, const uint8_t burst[24], uint32_t counter)
{
	struct eq_fwd_primary *p = user;
	struct eq_fwd_item *it = item_of(p, counter);

	if (it == NULL) {
		it = item_free(p);
		if (it == NULL) {
			return;
		}
		it->used = true;
		it->counter = counter;
		it->t0 = p->now;
		it->max_age_ms = RADIANT_ACT_SHIFTING_FORWARD_TIMEOUT_MS;
		it->terminal_only = false;
		it->own = false;
	}
	memcpy(it->burst, burst, 24);
	it->due = true;
	it->failed = 0u;
	it->gap = 0u;
	it->hold = 0;
}

void eq_fwd_primary_init(struct eq_fwd_primary *p, const uint8_t k_slot[16],
			 uint8_t slot, uint16_t devnum, uint32_t restored_end,
			 int (*persist)(void *user, uint32_t end),
			 void *persist_user)
{
	struct radiant_act_ctl_io io = {
		.user = p, .persist = io_persist, .send = io_send,
	};

	memset(p, 0, sizeof(*p));
	p->persist = persist;
	p->persist_user = persist_user;
	radiant_act_ctl_init(&p->ctl, k_slot, slot,
			     RADIANT_ACT_SHIFTING_DEVICE_TYPE, devnum,
			     restored_end, &io);
	p->ready = true;
}

void eq_fwd_primary_session(struct eq_fwd_primary *p, uint32_t session_id,
			    bool controlled)
{
	if (radiant_act_ctl_set_session(&p->ctl, session_id) != 0) {
		return;
	}
	if (controlled) {
		p->rc_done = true;
		p->rc_session = session_id;
	}
}

void eq_fwd_primary_time(struct eq_fwd_primary *p, int64_t now)
{
	p->now = now;
}

/* The largest age code whose age is not above `ms`: a forwarded command
 * carries what is left of the input's maximum age, never more (3.6). */
static uint8_t age_code_down(int64_t ms)
{
	uint8_t code = radiant_act_max_age_code(ms > 0 ? (uint32_t)ms : 0u);

	if (code > 1u && (int64_t)radiant_act_max_age_ms(code, 0u) > ms) {
		code--;
	}
	return code;
}

/* The limit of a forwarded command, to 10 ms. The age codes are a factor of two
 * apart (640, 1280), so 1000 ms went out as 640, and a press that arrived after
 * 0.7 s was refused. Instead: the next code up, and *early, the ms by which
 * the command says it is older than it is. The member then refuses it `ms` from
 * now, less EQ_FWD_FLIGHT_MS. It uses the age for nothing but this limit. */
static uint8_t age_code_exact(int64_t ms, int64_t *early)
{
	int64_t life = ms > EQ_FWD_FLIGHT_MS ? ms - EQ_FWD_FLIGHT_MS : 0;
	uint8_t code = radiant_act_max_age_code((uint32_t)life);

	/* at most 1280 ms (EQ_FWD_LIFE_MAX_MS), which an age can say */
	*early = radiant_act_max_age_ms(code, 0u) - life;
	return code;
}

static struct eq_fwd_item *item_of(struct eq_fwd_primary *p, uint32_t counter)
{
	for (size_t i = 0; i < EQ_FWD_OUT; i++) {
		if (p->out[i].used && p->out[i].counter == counter) {
			return &p->out[i];
		}
	}
	return NULL;
}

static struct eq_fwd_item *item_free(struct eq_fwd_primary *p)
{
	for (size_t i = 0; i < EQ_FWD_OUT; i++) {
		if (!p->out[i].used) {
			return &p->out[i];
		}
	}
	return NULL;
}

static bool link_send(void *user, const uint8_t *body, size_t len,
		      int64_t max_age_ms, uint32_t *handle)
{
	struct eq_fwd_primary *p = user;
	struct eq_fwd_item *it;
	uint32_t counter;
	int64_t early;
	uint8_t code;

	if (max_age_ms > EQ_FWD_LIFE_MAX_MS) {
		max_age_ms = EQ_FWD_LIFE_MAX_MS;
	}
	code = age_code_exact(max_age_ms, &early);
	if (p->clock != NULL) {
		p->now = p->clock();
	}
	if (!eq_fwd_primary_ready(p) || (it = item_free(p)) == NULL) {
		/* no session heard from the member, or no control session on
		 * it yet: *failed: member missing* */
		p->n.refused++;
		return false;
	}
	if (radiant_act_ctl_command(&p->ctl, p->now - early, body, len, code,
				    it->burst, &counter) != 0 ||
	    radiant_act_ctl_retransmit(&p->ctl, p->now, counter, it->burst) != 0) {
		p->n.refused++;
		return false;
	}
	it->used = true;
	it->counter = counter;
	it->t0 = p->now;
	it->max_age_ms = max_age_ms;
	it->due = true;
	it->terminal_only = false;
	it->own = false;
	it->failed = 0u;
	it->gap = 0u;
	it->hold = 0;
	p->cmd_t = p->now;
	*handle = counter;
	p->n.commands++;
	return true;
}

static bool link_result(void *user, uint32_t handle, uint8_t *state,
			uint8_t *reason)
{
	struct eq_fwd_primary *p = user;

	return radiant_act_ctl_result(&p->ctl, handle, state, reason);
}

/* The kind asks again (3.6, once after 1 s): the same procedure with its
 * age so far, resent until a terminal answer or its age is up. In parts nothing
 * more is sent (part_end()): the kind only waits longer for the answer. */
static bool link_retransmit(void *user, uint32_t handle)
{
	struct eq_fwd_primary *p = user;
	struct eq_fwd_item *it = item_of(p, handle);
	uint8_t burst[24];

	if (p->clock != NULL) {
		p->now = p->clock();
	}
	if (radiant_act_ctl_retransmit(&p->ctl, p->now, handle, burst) != 0) {
		return false;
	}
	if (it == NULL) {
		it = item_free(p);
		if (it == NULL) {
			return false;
		}
		it->used = true;
		it->counter = handle;
		it->t0 = p->now;
		it->max_age_ms = RADIANT_ACT_SHIFTING_FORWARD_TIMEOUT_MS;
		it->own = false;
		it->failed = 0u;
		it->gap = 0u;
	}
	memcpy(it->burst, burst, sizeof(burst));
	it->due = true;
	it->hold = 0;
	it->terminal_only = true;
	return true;
}

const struct radiant_act_shifting_link eq_fwd_link = {
	.send = link_send,
	.result = link_result,
	.retransmit = link_retransmit,
};

bool eq_fwd_primary_taken(const struct eq_fwd_primary *p)
{
	return p->ready && p->taken;
}

bool eq_fwd_primary_ready(const struct eq_fwd_primary *p)
{
	return p->ready && p->ctl.have_session && p->rc_done &&
	       p->rc_session == p->ctl.session_id &&
	       (p->verify == EQ_FWD_VERIFY_NONE ||
		p->verify == EQ_FWD_VERIFY_OK);
}

void eq_fwd_primary_verify_role(struct eq_fwd_primary *p)
{
	p->verify = EQ_FWD_VERIFY_PENDING;
	p->vr_out = false;
	p->vr_first = 0u;
	p->vr_tries = 0u;
	p->vr_wait = false;
	p->vr_room = false;
	p->vr_clock = false;    /* started by the next slot */
	p->vr_timed_out = false;
	p->vr_has_trim = false;
	p->vr_quiet = 0;
	p->vr_total = 0;
}

uint8_t eq_fwd_primary_verified(const struct eq_fwd_primary *p)
{
	return p->verify;
}

bool eq_fwd_primary_verify_timed_out(const struct eq_fwd_primary *p)
{
	return p->verify == EQ_FWD_VERIFY_FAILED && p->vr_timed_out;
}

/* The member shows it is working (owner ruling 41): the quiet time it is
 * allowed starts again. Only EQ_FWD_VERIFY_CAP_MS still ends the wait. */
static void verify_worked(struct eq_fwd_primary *p)
{
	if (p->verify == EQ_FWD_VERIFY_PENDING) {
		p->vr_quiet = 0;
	}
}

/* An answer of *busy* (reason 24) to the link's own Request Control or Set
 * Role: the member is there and working, so it is asked again after
 * EQ_FWD_RC_RETRY_MS and the try is not counted (owner ruling 19). */
static bool verify_busy(struct eq_fwd_primary *p, uint8_t state,
			uint8_t reason)
{
	if (p->verify != EQ_FWD_VERIFY_PENDING ||
	    state == RADIANT_ACT_COMPLETED || reason != RADIANT_ACT_R_BUSY) {
		return false;
	}
	verify_worked(p);
	if (p->vr_tries > 0u) {
		p->vr_tries--;
	}
	return true;
}

/* The give-up clock of an unconfirmed grouping (owner ruling 41), run at
 * each of the rear's slots: the time since the last one counts, at most
 * EQ_FWD_VERIFY_GAP_MS of it, so only time the rear runs is counted. */
static void verify_clock(struct eq_fwd_primary *p, int64_t now)
{
	int64_t dt;

	if (p->verify != EQ_FWD_VERIFY_PENDING || !p->ready) {
		return;
	}
	if (!p->vr_clock) {
		p->vr_clock = true;
		p->vr_last = now;
		return;
	}
	dt = now - p->vr_last;
	p->vr_last = now;
	if (dt < 0) {
		dt = 0;
	} else if (dt > EQ_FWD_VERIFY_GAP_MS) {
		dt = EQ_FWD_VERIFY_GAP_MS;
	}
	p->vr_quiet += dt;
	p->vr_total += dt;
	if (p->vr_quiet >= EQ_FWD_VERIFY_QUIET_MS ||
	    p->vr_total >= EQ_FWD_VERIFY_CAP_MS) {
		p->verify = EQ_FWD_VERIFY_FAILED;
		p->vr_timed_out = true;
		p->vr_out = false;
	}
}

/* A command of the link's own (Request Control, Set Role): an out item
 * kept until a terminal answer or its maximum age. */
static bool own_command(struct eq_fwd_primary *p, int64_t now,
			const uint8_t *body, size_t len, uint32_t *counter)
{
	struct eq_fwd_item *it = item_free(p);

	if (it == NULL ||
	    radiant_act_ctl_command(&p->ctl, now, body, len,
				    age_code_down(EQ_FWD_RC_MS), it->burst,
				    counter) != 0) {
		return false;
	}
	it->used = true;
	it->counter = *counter;
	it->t0 = now;
	it->max_age_ms = EQ_FWD_RC_MS;
	it->due = true;
	it->terminal_only = true;
	it->own = true;
	it->left = EQ_FWD_OWN_SLOTS;
	it->failed = 0u;
	it->gap = 0u;
	it->hold = 0;
	if (p->misses < UINT8_MAX) {
		p->misses++;            /* until it is answered */
	}
	return true;
}

/* How long after an unanswered own command began the next one does. */
static int64_t own_wait(const struct eq_fwd_primary *p, int64_t now)
{
	bool heard = p->n.heard != 0u && now - p->heard_t < EQ_FWD_SILENT_MS;
	int64_t cap = heard ? EQ_FWD_RC_HEARD_MAX_MS : EQ_FWD_RC_MAX_MS;
	int64_t w = EQ_FWD_RC_RETRY_MS;

	if (heard && p->verify == EQ_FWD_VERIFY_PENDING) {
		return w;               /* bounded by EQ_FWD_VERIFY_TRIES */
	}

	for (uint8_t i = 1u; i < p->misses && w < cap; i++) {
		w *= 2;
	}
	return w < cap ? w : cap;
}

/* A try of the verification counts only when the member was heard since
 * the last one: a member out of reach is waited for, not given up on. */
static void verify_try(struct eq_fwd_primary *p)
{
	if (p->verify == EQ_FWD_VERIFY_PENDING && p->n.heard != p->vr_heard) {
		p->vr_heard = p->n.heard;
		p->vr_tries++;
	}
}

/* An answer to Set Controller Role that says the slot is the coordinator, or
 * most likely is. The answer is verified under the slot's key and comes after
 * its Request Control, so the slot exists and is not pending; *not permitted*
 * then says that its role is no longer the configuration app's. This link asks
 * only after the grouping's own Set Role went unanswered, so that one ran. The
 * other way is another configuration app that gave the slot a role in between:
 * the answer does not tell the two apart. */
static bool role_held(uint8_t state, uint8_t reason)
{
	return state == RADIANT_ACT_COMPLETED ||
	       (state == RADIANT_ACT_REJECTED &&
		reason == RADIANT_ACT_R_NOT_PERMITTED);
}

/* The end of a link command that was tried with the counters `first` to
 * `last` in a row (nothing else is sent meanwhile). On a slow link the answer
 * to one try comes after the next has begun: *completed* for an earlier try
 * counts, or the primary would stay one answer behind for ever, and so does
 * *not permitted* for Set Role, whose slot has the role already
 * (role_held()). Any other refusal counts for the last try only. */
static bool own_result(struct eq_fwd_primary *p, uint32_t first, uint32_t last,
		       bool role, uint8_t *state, uint8_t *reason)
{
	if (radiant_act_ctl_result(&p->ctl, last, state, reason) &&
	    radiant_act_state_terminal(*state)) {
		return true;
	}
	if (first == 0u) {
		return false;           /* no try but the last is known */
	}
	/* further back the controller has forgotten them */
	for (uint32_t n = 1u; n <= last - first && n < RADIANT_ACT_CTL_PROCS; n++) {
		uint32_t c = last - n;

		if (radiant_act_ctl_result(&p->ctl, c, state, reason) &&
		    (role ? role_held(*state, *reason)
			  : *state == RADIANT_ACT_COMPLETED)) {
			struct eq_fwd_item *it = item_of(p, last);

			if (it != NULL) {
				it->used = false;       /* not needed any more */
			}
			return true;
		}
	}
	return false;
}

/* An unconfirmed grouping (eq_fwd_primary_verify_role()): once the slot's
 * control session is open, Set Controller Role of the slot to *bike
 * coordinator* again. Completed: it was still a configuration app slot and
 * is the coordinator now. *Rejected: not permitted*: the slot has already
 * left the configuration app role, as role_held() explains. Anything else, or
 * EQ_FWD_VERIFY_TRIES tries the member heard and never answered: failed,
 * the pairing must be repeated. */
static void verify_role(struct eq_fwd_primary *p, int64_t now)
{
	uint8_t body[3] = {
		RADIANT_ACT_OP_SET_ROLE, p->ctl.slot, RADIANT_ACT_ROLE_COORDINATOR,
	};
	uint8_t state;
	uint8_t reason;

	if (p->vr_out) {
		if (own_result(p, p->vr_first, p->vr_counter, true, &state,
			       &reason)) {
			p->vr_out = false;
			p->vr_first = 0u;
			if (verify_busy(p, state, reason)) {
				p->vr_wait = true;      /* again, after a wait */
				p->vr_t = now;
				return;
			}
			if (p->vr_room && state == RADIANT_ACT_REJECTED &&
			    reason == RADIANT_ACT_R_CONTROLLERS_FULL) {
				p->vr_wait = true;      /* a try all the same */
				p->vr_t = now;
				return;
			}
			p->verify = role_held(state, reason)
					    ? EQ_FWD_VERIFY_OK
					    : EQ_FWD_VERIFY_FAILED;
			return;
		}
		if (now - p->vr_t <= own_wait(p, now)) {
			return;
		}
		p->vr_out = false;
	}
	if (p->vr_wait) {
		if (now - p->vr_t <= EQ_FWD_RC_RETRY_MS) {
			return;
		}
		p->vr_wait = false;
	}
	if (p->vr_tries >= EQ_FWD_VERIFY_TRIES) {
		p->verify = EQ_FWD_VERIFY_FAILED;
		return;
	}
	if (own_command(p, now, body, sizeof(body), &p->vr_counter)) {
		if (p->vr_first == 0u) {
			p->vr_first = p->vr_counter;
		}
		p->vr_out = true;
		p->vr_t = now;
		verify_try(p);
	}
}

/* A tagged answer came: the session it came under is the member's. */
static void trial_end(struct eq_fwd_primary *p)
{
	if (p->trial && p->ctl.session_id == p->trial_old) {
		p->has_stranger = true;
		p->stranger = p->trial_new;
		p->stranger_seen = true;
	}
	p->trial = false;
}

/* Request Control was not answered: under the other id then. */
static void trial_other(struct eq_fwd_primary *p)
{
	if (p->trial) {
		(void)radiant_act_ctl_set_session(
			&p->ctl, p->ctl.session_id == p->trial_old
					 ? p->trial_new : p->trial_old);
		p->rc_t = 0;
	}
}

/* Page 48 with session `id`: false when it is another front's. */
static bool trial_page48(struct eq_fwd_primary *p, uint32_t id)
{
	if (p->has_stranger && id == p->stranger) {
		return false;
	}
	if (!p->ctl.have_session || id == p->ctl.session_id) {
		return true;
	}
	if (p->trial) {
		if (id == p->trial_old || id == p->trial_new) {
			return false;   /* both are being asked */
		}
		p->trial_new = id;
	} else if (p->rc_done && p->rc_session == p->ctl.session_id) {
		p->trial = true;
		p->trial_old = p->ctl.session_id;
		p->trial_new = id;
	}
	return true;
}

/* Request Control on the member's slot, once per member session. */
static void control_session(struct eq_fwd_primary *p, int64_t now)
{
	static const uint8_t rc[] = {
		RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 0xFF, 0xFF,
	};
	uint8_t state;
	uint8_t reason;

	verify_clock(p, now);
	if (!p->ready || !p->ctl.have_session || p->taken) {
		return;
	}
	if (p->rc_out) {
		if (p->rc_session != p->ctl.session_id) {
			p->rc_out = false;      /* a new session: ask again */
		} else if (own_result(p, p->rc_first, p->rc_counter, false,
				      &state, &reason)) {
			p->rc_out = false;
			p->rc_first = 0u;
			p->rc_done = state == RADIANT_ACT_COMPLETED;
			p->rc_t = now;
			trial_end(p);
			p->taken = state == RADIANT_ACT_REJECTED &&
				   reason == RADIANT_ACT_R_NOT_PERMITTED;
			if (!p->rc_done && verify_busy(p, state, reason)) {
				return; /* again after EQ_FWD_RC_RETRY_MS */
			}
			if (!p->rc_done && p->verify == EQ_FWD_VERIFY_PENDING) {
				p->verify = EQ_FWD_VERIFY_FAILED;
			}
			return;
		} else if (now - p->rc_t <= own_wait(p, now)) {
			return;
		} else {
			p->rc_out = false;
			trial_other(p);
		}
	}
	if (p->rc_done && p->rc_session == p->ctl.session_id) {
		if (p->verify == EQ_FWD_VERIFY_PENDING) {
			verify_role(p, now);
		}
		return;
	}
	if (p->verify == EQ_FWD_VERIFY_PENDING) {
		/* the member is heard (its session is known) and the slot's
		 * key goes unanswered: not its slot any more */
		if (p->vr_tries >= EQ_FWD_VERIFY_TRIES) {
			p->verify = EQ_FWD_VERIFY_FAILED;
			return;
		}
	}
	if (!p->rc_done && p->rc_session == p->ctl.session_id &&
	    p->rc_t != 0 && now - p->rc_t < EQ_FWD_RC_RETRY_MS) {
		return;                 /* refused: not again at once */
	}
	if (item_free(p) == NULL) {
		return;
	}
	p->rc_done = false;
	if (!own_command(p, now, rc, sizeof(rc), &p->rc_counter)) {
		return;
	}
	if (p->rc_first == 0u || p->rc_session != p->ctl.session_id) {
		p->rc_first = p->rc_counter;
	}
	p->vr_first = 0u;       /* Set Role begins again after it */
	p->vr_out = false;      /* one sent in the session before is no answer */
	p->rc_out = true;
	p->rc_session = p->ctl.session_id;
	p->rc_t = now;
	verify_try(p);
}

/* The awake grid, in us: 273 counts, and the 30 slots of a standby step. */
#define SLOT_US 8331
#define STEP_US (30 * SLOT_US)
#define BURST_SLOTS 3u          /* one that nobody acknowledges */
/* The next slot is asked for just after a broadcast, and up to 4.5 ms after
 * the third slot's start when a burst has failed: whole slots, less this. */
#define TAKE_EARLY_US 2500

/* The slot that would be sent next, 1 to 30 (30: the kept one). */
static uint32_t next_slot(const struct eq_fwd_primary *p, int64_t now)
{
	int64_t in = ((now - p->kept_t) * 1000) % STEP_US;

	return (uint32_t)((in + TAKE_EARLY_US) / SLOT_US) + 1u;
}

/* The next slot stays a broadcast, though `it` waits for one
 * (EQ_FWD_KEPT_BURSTS). */
static bool leave_out(const struct eq_fwd_primary *p,
		      const struct eq_fwd_item *it, int64_t now)
{
	uint32_t next = next_slot(p, now);

	return p->has_kept && it->failed < EQ_FWD_KEPT_BURSTS &&
	       next < 30u && next + BURST_SLOTS > 30u;
}

bool eq_fwd_primary_room(const struct eq_fwd_primary *p, int64_t now)
{
	uint32_t next = next_slot(p, now);

	return p->flight == 0u &&
	       !(p->has_kept && next < 30u && next + BURST_SLOTS > 30u);
}

int32_t eq_fwd_primary_wait(const struct eq_fwd_primary *p, int64_t now)
{
	int64_t left;

	if (p->flight != 0u) {
		return -1;
	}
	for (size_t i = 0; i < EQ_FWD_OUT; i++) {
		if (!p->out[i].used || !leave_out(p, &p->out[i], now)) {
			continue;
		}
		left = STEP_US - ((now - p->kept_t) * 1000) % STEP_US;
		left = left / 1000 - EQ_FWD_KEPT_LEAD_MS;
		return left > 0 ? (int32_t)left : -1;
	}
	return -1;
}

void eq_fwd_primary_standby(struct eq_fwd_primary *p, int64_t now)
{
	p->has_kept = true;
	p->kept_t = now;
}

int32_t eq_fwd_primary_other(const struct eq_fwd_primary *p, int64_t t)
{
	int64_t off;

	if (!p->ready || !p->has_kept) {
		return -1;
	}
	off = ((t - p->kept_t) * 1000) % STEP_US;
	if (off < 0) {
		off += STEP_US;
	}
	if (off > EQ_FWD_OTHER_AFTER_MS * 1000 &&
	    off < STEP_US - EQ_FWD_OTHER_BEFORE_MS * 1000) {
		return -1;
	}
	return (int32_t)(((EQ_FWD_OTHER_AT_MS * 1000 - off + STEP_US) % STEP_US) /
			 1000);
}

void eq_fwd_primary_sent(struct eq_fwd_primary *p, int64_t now, bool ok)
{
	struct eq_fwd_item *it;

	if (p->flight == 0u) {
		return;
	}
	it = &p->out[p->flight - 1u];
	p->flight = 0u;
	if (!it->used) {
		return;
	}
	if (ok) {
		it->failed = 0u;
		it->hold = now + EQ_FWD_ANSWER_MS;
	} else if (now - p->flight_t < EQ_FWD_SENT_MS) {
		it->hold = now + EQ_FWD_SLOT_MS;
		if (it->own) {
			it->left++;
		}
	} else {
		if (it->failed < UINT8_MAX) {
			it->failed++;
		}
		if (it->failed >= EQ_FWD_GAP_AFTER) {
			it->gap = EQ_FWD_GAP_SLOTS;
		}
	}
}

bool eq_fwd_primary_take(struct eq_fwd_primary *p, int64_t now,
			 uint8_t burst[24])
{
	p->now = now;
	control_session(p, now);
	for (size_t i = 0; i < EQ_FWD_OUT; i++) {
		struct eq_fwd_item *it = &p->out[i];
		uint8_t state;
		uint8_t reason;
		int err;

		if (!it->used) {
			continue;
		}
		if (radiant_act_ctl_result(&p->ctl, it->counter, &state,
					   &reason) &&
		    (!it->terminal_only || radiant_act_state_terminal(state))) {
			it->used = false;     /* the member has it */
			continue;
		}
		if (now - it->t0 > it->max_age_ms) {
			it->used = false;     /* past its age: never run late */
			continue;
		}
		if (it->own && (it->left == 0u ||
				(now - it->t0) * 1000 > EQ_FWD_OWN_SLOTS * SLOT_US)) {
			continue;             /* sent enough: its answer may come */
		}
		if (now < it->hold) {
			continue;             /* the member has it: its answer */
		}
		if (it->gap != 0u) {
			it->gap--;
			if (!p->has_kept || it->failed >= EQ_FWD_KEPT_BURSTS ||
			    next_slot(p, now) != 30u) {
				continue;
			}
			it->gap = 0u;   /* the kept slot is a burst's */
		}
		if (leave_out(p, it, now)) {
			continue;
		}
		/* the first time too: it can have waited for this slot, and
		 * the burst says how old the command is */
		err = radiant_act_ctl_retransmit(&p->ctl, now, it->counter,
						 it->burst);
		if (err == -ETIMEDOUT || (err != 0 && !it->due)) {
			it->used = false;     /* retired, or past 2.52 s */
			continue;
		}
		it->due = false;
		if (it->own) {
			it->left--;
		}
		memcpy(burst, it->burst, 24);
		p->flight = (uint8_t)(i + 1u);
		p->flight_t = now;
		p->n.sent++;
		return true;
	}
	return false;
}

/* When the parts of a command end. A press: when the member begins to refuse it
 * as too old (age_code_exact()), by the controller's record of it and not by
 * it->t0, which starts again when the kind asks again for a press whose item is
 * gone. */
static int64_t part_end(const struct eq_fwd_primary *p, const struct eq_fwd_item *it)
{
	if (it->own) {
		return it->t0 + it->max_age_ms;
	}
	for (size_t i = 0; i < RADIANT_ACT_CTL_PROCS; i++) {
		const struct radiant_act_ctl_proc *r = &p->ctl.procs[i];

		if (r->used && r->counter == it->counter) {
			return r->t0_ms + radiant_act_max_age_ms(r->max_age_code, 0u);
		}
	}
	return it->t0;          /* forgotten there: over */
}

/* The command of out[i] is still to be sent; frees one that is over. */
static bool part_wanted(struct eq_fwd_primary *p, size_t i, int64_t now)
{
	struct eq_fwd_item *it = &p->out[i];
	uint8_t state;
	uint8_t reason;

	if (!it->used) {
		return false;
	}
	if ((radiant_act_ctl_result(&p->ctl, it->counter, &state, &reason) &&
	     (!it->terminal_only || radiant_act_state_terminal(state))) ||
	    now >= part_end(p, it)) {
		it->used = false;       /* the member has it, or too late */
		return false;
	}
	return !it->own || (now - it->t0) * 1000 <= EQ_FWD_OWN_SLOTS * SLOT_US;
}

/* A new copy of out[i], with the age it has when the next one is due: 0, or an
 * error when the command is over. */
static int copy_make(struct eq_fwd_primary *p, struct eq_fwd_item *it, int64_t now)
{
	int64_t end = part_end(p, it);
	int64_t at = now + EQ_FWD_COPY_MS;
	int err;

	err = radiant_act_ctl_retransmit(&p->ctl, at < end ? at : end, it->counter,
					 it->burst);
	if (err != 0 && (err == -ETIMEDOUT || !it->due)) {
		return err;
	}
	p->copy_no = (uint8_t)((p->copy_no + 1u) & 0x0Fu);
	it->copy_no = p->copy_no;
	it->copy_t = now;
	it->due = false;
	return 0;
}

/* The command the next pass is for: the oldest, until it is answered or over,
 * since a member that has had a later one refuses it. They took turns after
 * six passes (250 ms). A member in standby needs about 320 ms to wake and hear a
 * command, so it often had the second of two quick presses first and lost the
 * first. EQ_FWD_OUT: none. */
static size_t pass_for(struct eq_fwd_primary *p, int64_t now)
{
	size_t old = EQ_FWD_OUT;

	for (size_t i = 0; i < EQ_FWD_OUT; i++) {
		if (part_wanted(p, i, now) &&
		    (old == EQ_FWD_OUT || p->out[i].counter < p->out[old].counter)) {
			old = i;
		}
	}
	return old;
}

/* A pass begins: its command, and a new copy of it unless it has a fresh one. */
static bool pass_begin(struct eq_fwd_primary *p, int64_t now)
{
	size_t i;

	p->copy_at = 0u;
	while ((i = pass_for(p, now)) < EQ_FWD_OUT) {
		struct eq_fwd_item *it = &p->out[i];

		if ((it->due || now - it->copy_t >= EQ_FWD_COPY_MS) &&
		    copy_make(p, it, now) != 0) {
			it->used = false;
			continue;
		}
		p->copy_at = (uint8_t)(i + 1u);
		p->copy_part = 0u;
		if (it->failed < UINT8_MAX) {
			it->failed++;           /* passes */
		}
		p->n.sent++;
		return true;
	}
	return false;
}

static void part_page(const uint8_t cmd[24], uint8_t no, uint8_t part, uint8_t page[8])
{
	page[0] = EQ_FWD_PAGE;
	page[1] = (uint8_t)(part | (no << 4));
	if (part < EQ_FWD_DATA_PARTS) {
		memcpy(&page[2], &cmd[6u * part], 6);
		return;
	}
	for (size_t i = 0; i < 6u; i++) {
		page[2u + i] = cmd[i] ^ cmd[6u + i] ^ cmd[12u + i] ^ cmd[18u + i];
	}
}

bool eq_fwd_primary_lent(const struct eq_fwd_primary *p, int64_t now)
{
	return p->lent_left != 0u && now - p->lent_t < EQ_FWD_FLIGHT_MS;
}

bool eq_fwd_primary_lend(struct eq_fwd_primary *p, int64_t now, const uint8_t cmd[24])
{
	if (eq_fwd_primary_lent(p, now)) {
		return false;
	}
	p->copy_no = (uint8_t)((p->copy_no + 1u) & 0x0Fu);
	p->lent_no = p->copy_no;
	p->lent_left = EQ_FWD_LENT_PASSES * EQ_FWD_PARTS;
	p->lent_t = now;
	memcpy(p->lent, cmd, sizeof(p->lent));
	return true;
}

static bool lent_part(struct eq_fwd_primary *p, int64_t now, uint8_t page[8])
{
	if (!eq_fwd_primary_lent(p, now)) {
		return false;
	}
	p->lent_left--;
	part_page(p->lent, p->lent_no, p->lent_left % EQ_FWD_PARTS, page);
	return true;
}

bool eq_fwd_primary_part(struct eq_fwd_primary *p, int64_t now, uint8_t page[8])
{
	struct eq_fwd_item *it;

	p->now = now;
	control_session(p, now);
	if (p->copy_at != 0u && p->copy_part < EQ_FWD_PARTS &&
	    (!part_wanted(p, p->copy_at - 1u, now) || p->out[p->copy_at - 1u].due)) {
		p->copy_part = EQ_FWD_PARTS;    /* answered, or rebuilt */
	}
	if (p->copy_at == 0u || p->copy_part >= EQ_FWD_PARTS) {
		/* a member at 8190 counts may hear the kept slot only: a part there */
		if (p->copy_gap != 0u && !(p->has_kept && next_slot(p, now) == 30u)) {
			p->copy_gap--;
			return false;
		}
		p->copy_gap = 0u;
		if (!pass_begin(p, now)) {
			return lent_part(p, now, page);
		}
	}
	it = &p->out[p->copy_at - 1u];
	part_page(it->burst, it->copy_no, p->copy_part, page);
	p->copy_part++;
	if (p->copy_part == EQ_FWD_PARTS && it->failed >= EQ_FWD_PASSES) {
		p->copy_gap = EQ_FWD_PASS_GAP;
	}
	return true;
}

/* The member answered `counter` under the slot's key: *stale session* says
 * that the slot has no control session there, though this side thinks so. A
 * member that resumed its session without it (a warm restart) shows the same
 * session id, so nothing else would ever ask again. Only for a command sent after
 * the last Request Control: the answer to an earlier one, late or replayed, says
 * nothing of the control session there is now. *Not permitted* may say that the
 * member follows another primary now: Request Control tells. (To Set Role it
 * says something else: role_held().) */
static void control_lost(struct eq_fwd_primary *p, uint32_t counter)
{
	uint8_t state;
	uint8_t reason;

	if (p->rc_done && p->rc_session == p->ctl.session_id &&
	    counter > p->rc_counter &&
	    radiant_act_ctl_result(&p->ctl, counter, &state, &reason) &&
	    state == RADIANT_ACT_REJECTED &&
	    (reason == RADIANT_ACT_R_STALE_SESSION ||
	     (reason == RADIANT_ACT_R_NOT_PERMITTED &&
	      p->verify != EQ_FWD_VERIFY_PENDING && counter > p->vr_counter))) {
		p->rc_done = false;
		p->rc_first = 0u;
		p->rc_t = 0;            /* in the next slot */
	}
}

void eq_fwd_primary_hear(struct eq_fwd_primary *p, int64_t now,
			 const uint8_t *data, size_t len)
{
	uint32_t counter;
	bool back = p->n.heard == 0u || now - p->heard_t >= EQ_FWD_SILENT_MS;
	struct radiant_act_p48 p48;

	p->now = now;
	if (len == 8u && data[0] == RADIANT_ACT_PAGE_DISCOVERY &&
	    radiant_act_p48_decode(data, &p48) == 0) {
		if (!trial_page48(p, p48.session_id)) {
			return;
		}
		if (p->taken) {
			/* it follows a channel of ours, perhaps this slot too */
			p->taken = false;
			p->rc_out = false;
			p->rc_t = 0;
		}
	}
	p->n.heard++;
	p->heard_t = now;
	if (back || (len == 8u && data[0] == RADIANT_ACT_PAGE_DISCOVERY)) {
		p->misses = 0;
	}
	if (back && len == 8u && !p->rc_done) {
		p->rc_out = false;      /* it is back: asked in the next slot */
		p->rc_t = 0;
	}
	if (back && len == 8u && p->verify == EQ_FWD_VERIFY_PENDING) {
		p->vr_out = false;
	}
	if (len == 8u && (data[0] == 1u || data[0] == 2u)) {
		memcpy(data[0] == 1u ? p->p1 : p->p2, data, 8);
		if (data[0] == 1u) {
			struct radiant_act_shifting_p1 p1;

			p->has_p1 = true;
			p->p1_t = now;
			/* moving or with a request: a trim, a reference run, a
			 * shift (owner ruling 41) */
			if (radiant_act_shifting_p1_decode(data, &p1) == 0 &&
			    (p1.moving || p1.request_present)) {
				verify_worked(p);
			}
		} else {
			p->has_p2 = true;
			p->p2_t = now;
			/* its trim changed: the alignment trim at work */
			if (p->vr_has_trim && (int8_t)data[2] != p->vr_trim) {
				verify_worked(p);
			}
			p->vr_has_trim = true;
			p->vr_trim = (int8_t)data[2];
		}
		return;
	}
	if (p->ready &&
	    radiant_act_ctl_hear(&p->ctl, now, data, len, &counter) == 1) {
		p->misses = 0;
		p->n.results++;
		control_lost(p, counter);
	}
}

void eq_fwd_primary_member_pages(const struct eq_fwd_primary *p, int64_t now,
				 int64_t max_age_ms, const uint8_t **p1,
				 const uint8_t **p2)
{
	*p1 = p->has_p1 && now - p->p1_t <= max_age_ms ? p->p1 : NULL;
	*p2 = p->has_p2 && now - p->p2_t <= max_age_ms && *p1 != NULL ? p->p2
								    : NULL;
}

bool eq_fwd_primary_busy(const struct eq_fwd_primary *p)
{
	for (size_t i = 0; i < EQ_FWD_OUT; i++) {
		if (p->out[i].used) {
			return true;
		}
	}
	return false;
}

/* ── The member ─────────────────────────────────────────────────────────── */

void eq_fwd_member_init(struct eq_fwd_member *m, uint8_t slot)
{
	memset(m, 0, sizeof(*m));
	m->slot = slot;
}

bool eq_fwd_member_wants(const struct eq_fwd_member *m, const uint8_t first[8])
{
	/* 0xFF, no slot, matches none */
	return first[0] == RADIANT_ACT_PAGE_COMMAND && (first[1] & 0x0Fu) == m->slot;
}

void eq_fwd_member_synced(struct eq_fwd_member *m)
{
	m->told = false;
	m->tell_ms = 0u;
	m->has_last = false;    /* and the state pages */
}

/* The message waiting that a new one of its kind replaces: the same page, or
 * an answer to the same command. Not the one with the radio, unless `any`. */
static struct eq_fwd_up *up_find(struct eq_fwd_member *m, uint8_t len,
				 uint8_t page, uint32_t counter, bool any)
{
	for (uint8_t i = 0; i < m->up_n; i++) {
		struct eq_fwd_up *u = &m->up[i];

		if (u->len == len && (any || !m->up_out || i != m->up_at) &&
		    (len == 8u ? u->data[0] == page : u->counter == counter)) {
			return u;
		}
	}
	return NULL;
}

static bool up_push(struct eq_fwd_member *m, const uint8_t *data, uint8_t len,
		    uint32_t counter)
{
	struct eq_fwd_up *u = up_find(m, len, data[0], counter, false);

	if (u == NULL) {
		if (m->up_n == EQ_FWD_UP) {
			m->n.up_dropped++;
			return false;
		}
		u = &m->up[m->up_n++];
	}
	memset(u, 0, sizeof(*u));
	u->len = len;
	u->counter = counter;
	memcpy(u->data, data, len);
	return true;
}

static void untrack(struct eq_fwd_track *t)
{
	t->used = false;
}

/* The whole command to the core. A coordinator slot that is not the one followed
 * goes there without a role that commands, so the core refuses it as it does
 * any other, its counter used up. Request Control, which no role is refused,
 * is refused here: every copy gets this answer, as the procedure holds it. */
static struct radiant_act_proc *receive(struct eq_fwd_member *m,
					struct radiant_act_core *c, int64_t now,
					const uint8_t cmd[24], bool *foreign)
{
	uint8_t index = cmd[1] & 0x0Fu;
	uint8_t op = cmd[8];
	struct radiant_act_slot *s = radiant_act_slot_of(c, index);
	struct radiant_act_proc *p;
	uint32_t id;

	if (index != m->slot && m->strange && !m->guess && op == RADIANT_ACT_OP_SET_ROLE) {
		m->n.foreign++;
		return NULL;
	}
	*foreign = s != NULL && index != m->slot && !m->guess && !s->pending &&
		   s->role == RADIANT_ACT_ROLE_COORDINATOR;
	if (!*foreign) {
		return radiant_act_radiant_receive(c, now, cmd, 24);
	}
	id = s->key_id;
	s->role = RADIANT_ACT_ROLE_OBSERVER;
	p = radiant_act_radiant_receive(c, now, cmd, 24);
	if (s->used && s->key_id == id) {       /* it did not remove itself */
		s->role = RADIANT_ACT_ROLE_COORDINATOR;
	}
	if (p != NULL && op == RADIANT_ACT_OP_REQUEST_CONTROL &&
	    p->state == RADIANT_ACT_COMPLETED) {
		p->state = RADIANT_ACT_REJECTED;
		p->reason = RADIANT_ACT_R_NOT_PERMITTED;
	}
	return p;
}

static struct radiant_act_proc *member_command(struct eq_fwd_member *m,
					       struct radiant_act_core *c,
					       int64_t now, const uint8_t cmd[24]);

struct radiant_act_proc *eq_fwd_member_part(struct eq_fwd_member *m,
					    struct radiant_act_core *c,
					    int64_t now, const uint8_t page[8])
{
	const uint8_t all = (1u << EQ_FWD_PARTS) - 1u;
	uint8_t part = page[1] & 7u;
	uint8_t no = page[1] >> 4;
	struct eq_fwd_copy *k = &m->copy[no & 1u];
	uint8_t cmd[24];
	uint8_t gone;

	if (page[0] != EQ_FWD_PAGE || (page[1] & 0x08u) != 0u || part >= EQ_FWD_PARTS) {
		return NULL;
	}
	/* its number comes round again after 16 copies */
	if (k->have == 0u || no != k->no || now - k->t > EQ_FWD_COPY_HELD_MS) {
		k->have = 0u;
		k->no = no;
		k->t = now;
	}
	memcpy(k->part[part], &page[2], 6);
	k->have |= (uint8_t)(1u << part);
	gone = all & (uint8_t)~k->have;
	if ((gone & (gone - 1u)) != 0u) {
		return NULL;                    /* two are missing */
	}
	for (size_t i = 0; i < EQ_FWD_DATA_PARTS; i++) {
		for (size_t j = 0; j < 6u; j++) {
			cmd[6u * i + j] = (gone & (1u << i)) == 0u
						  ? k->part[i][j]
						  : k->part[0][j] ^ k->part[1][j] ^
							    k->part[2][j] ^ k->part[3][j] ^
							    k->part[4][j] ^ k->part[i][j];
		}
	}
	k->have = 0u;
	return member_command(m, c, now, cmd);
}

struct radiant_act_proc *eq_fwd_member_burst(struct eq_fwd_member *m,
					     struct radiant_act_core *c,
					     int64_t now, uint8_t seq,
					     bool last, const uint8_t data[8])
{
	struct radiant_act_proc *p = NULL;

	if (seq == 0u) {
		m->burst_n = 0;
	}
	if (m->burst_n < 3u && seq == m->burst_n) {
		memcpy(&m->burst[8u * m->burst_n], data, 8);
		m->burst_n++;
	} else {
		m->burst_n = 4u;        /* a packet missing: not this burst */
	}
	if (!last) {
		return NULL;
	}
	if (m->burst_n == 3u) {
		p = member_command(m, c, now, m->burst);
	}
	m->burst_n = 0;
	return p;
}

/* A whole command from the primary: the core's, and its answer goes up. */
static struct radiant_act_proc *member_command(struct eq_fwd_member *m,
					       struct radiant_act_core *c,
					       int64_t now, const uint8_t cmd[24])
{
	bool foreign = false;
	struct radiant_act_proc *p = receive(m, c, now, cmd, &foreign);

	if (p == NULL) {
		return NULL;
	}
	if (foreign) {
		m->n.foreign++;
	} else {
		m->n.received++;
	}
	/* whoever asked on this channel is answered on it */
	if (p->has_counter) {
		uint8_t idx = radiant_act_proc_index(c, p);
		struct eq_fwd_track *free_t = NULL;
		/* its answer still waits here: it needs no second one */
		bool queued = up_find(m, 16u, 0u, p->counter, true) != NULL;
		bool have = false;

		for (size_t i = 0; i < EQ_FWD_TRACK; i++) {
			struct eq_fwd_track *t = &m->track[i];

			if (t->used && t->proc == idx && t->serial == p->serial) {
				/* a repeat: its answer goes up again */
				if (!queued) {
					t->state = 0xFF;
				}
				have = true;
			} else if (!t->used && free_t == NULL) {
				free_t = t;
			}
		}
		have = have || (queued && radiant_act_proc_terminal(p));
		if (!have && free_t == NULL) {
			/* full: the oldest procedure's entry is reused */
			free_t = &m->track[0];
			for (size_t i = 1; i < EQ_FWD_TRACK; i++) {
				if ((int32_t)(m->track[i].serial -
					      free_t->serial) < 0) {
					free_t = &m->track[i];
				}
			}
		}
		if (!have) {
			free_t->used = true;
			free_t->proc = idx;
			free_t->serial = p->serial;
			free_t->state = 0xFF;
		}
	}
	eq_fwd_member_poll(m, c, now);
	return p;
}

static void relay_result(struct eq_fwd_member *m, struct radiant_act_core *c,
			 struct eq_fwd_track *t)
{
	struct radiant_act_proc *p = radiant_act_proc_at(c, t->proc);
	const struct radiant_act_slot *s =
		p != NULL ? radiant_act_slot_of(c, p->slot) : NULL;
	const struct radiant_sec_key *k =
		s != NULL && s->has_key ? &s->k_sess
		: p != NULL && c->removed_key_valid && c->removed_slot == p->slot
			? &c->removed_k_sess /* it removed itself */
			: NULL;
	struct radiant_act_peer peer = {
		.device_type = c->device_type,
		.devnum = c->cfg.devnum,
		.session_id = c->session_id,
		.slot = p != NULL ? p->slot : 0xFFu,
	};
	uint8_t page[8];
	uint8_t both[16];

	if (p == NULL || !p->used || p->serial != t->serial || k == NULL) {
		untrack(t);
		return;
	}
	if (t->state == p->state && t->reason == p->reason &&
	    t->progress == p->progress) {
		return;
	}
	{
		/* page 33 as the core builds it (its tagged answer) */
		struct radiant_act_p33 f = {
			.state = p->state,
			.slot = p->slot & 0x0Fu,
			.procedure = p->number,
			.reason = p->reason,
			.progress = p->progress,
			.remaining = p->remaining,
			.seq = c->seq,
			.reason_class = p->reason_class,
		};

		radiant_act_p33_encode(&f, page);
	}
	if (radiant_act_tagged_page(k, &peer, p->counter, page,
				    both) != 0 ||
	    !up_push(m, both, 16u, p->counter)) {
		return;                 /* tried again at the next poll */
	}
	t->state = p->state;
	t->reason = p->reason;
	t->progress = p->progress;
	if (radiant_act_proc_terminal(p)) {
		untrack(t);
	}
}

void eq_fwd_member_poll(struct eq_fwd_member *m, struct radiant_act_core *c,
			int64_t now)
{
	if (m->slot == 0xFFu) {
		return;
	}
	if (m->told_id != c->session_id) {
		m->told = false;
		m->tell_ms = 0u;
	}
	if (!m->told ||
	    (m->n.received == m->told_rx && now - m->told_t >= m->tell_ms)) {
		uint8_t p48[8];

		radiant_act_page48(c, p48);
		if (up_push(m, p48, 8u, 0u)) {
			m->told = true;
			m->told_id = c->session_id;
			m->told_t = now;
			m->told_rx = m->n.received;
			if (m->tell_ms == 0u) {
				m->tell_ms = EQ_FWD_TELL_MS;
			} else if (m->tell_ms < EQ_FWD_TELL_MAX_MS) {
				m->tell_ms *= 2u;
			}
		}
	}
	for (size_t i = 0; i < EQ_FWD_TRACK; i++) {
		if (m->track[i].used) {
			relay_result(m, c, &m->track[i]);
		}
	}
	if (!m->unlocked) {
		uint8_t p1[8];
		uint8_t p2[8];

		radiant_act_shifting_page1_raw(c, p1);
		radiant_act_shifting_page2_raw(c, p2);
		/* on a change, at most every EQ_FWD_STATE_MS; unchanged, again
		 * every EQ_FWD_REFRESH_MS, so the primary's copy stays fresh */
		if ((!m->has_last || memcmp(&p1[2], &m->last_p1[2], 5) != 0 ||
		     memcmp(&p2[2], &m->last_p2[2], 6) != 0 ||
		     now - m->state_t >= EQ_FWD_REFRESH_MS) &&
		    (!m->has_last || now - m->state_t >= EQ_FWD_STATE_MS) &&
		    m->up_n + 2u <= EQ_FWD_UP) {
			(void)up_push(m, p1, 8u, 0u);
			(void)up_push(m, p2, 8u, 0u);
			memcpy(m->last_p1, p1, 8);
			memcpy(m->last_p2, p2, 8);
			m->has_last = true;
			m->state_t = now;
		}
	}
}

bool eq_fwd_member_take(struct eq_fwd_member *m, uint8_t out[16], uint8_t *len)
{
	const struct eq_fwd_up *u;

	if (m->up_out || m->up_n == 0u) {
		return false;
	}
	/* Page 48 before the answers it lets the primary verify; the answers
	 * before the state pages, which a shift changes at the same time. */
	m->up_at = 0u;
	for (uint8_t i = 0; i < m->up_n; i++) {
		if (m->up[i].len == 8u &&
		    m->up[i].data[0] == RADIANT_ACT_PAGE_DISCOVERY) {
			m->up_at = i;
			break;
		}
		if (m->up[i].len == 16u && m->up[m->up_at].len != 16u) {
			m->up_at = i;
		}
	}
	u = &m->up[m->up_at];
	memcpy(out, u->data, u->len);
	*len = u->len;
	m->up_out = true;
	return true;
}

void eq_fwd_member_sent(struct eq_fwd_member *m, bool ok)
{
	struct eq_fwd_up *u;

	if (!m->up_out) {
		return;
	}
	m->up_out = false;
	u = &m->up[m->up_at];
	if (!ok && ++u->tries < EQ_FWD_UP_TRIES) {
		return;                 /* the same message in the next slot */
	}
	if (ok) {
		m->n.relayed++;
	} else {
		m->n.up_failed++;
		if (u->len == 8u && u->data[0] == RADIANT_ACT_PAGE_DISCOVERY) {
			m->told = false; /* page 48 goes again */
		} else if (u->len == 8u) {
			m->has_last = false;
		}
	}
	m->up_n--;
	memmove(u, u + 1, (size_t)(m->up_n - m->up_at) * sizeof(*u));
}

/* ── The member's listening period ──────────────────────────────────────── */

bool eq_fwd_pace_heard(struct eq_fwd_pace *p, int64_t now, bool fast, bool standby)
{
	if (p->cut) {
		p->cut = false;
		eq_fwd_pace_awake(p);
	}
	if (!fast) {
		return p->awake || (!standby && now >= p->slow_until);
	}
	if (!p->found) {
		p->found = true;
		p->since = now;
	} else if (now - p->since >= EQ_FWD_FAST_HELD_MS) {
		p->slow_ms = 0u;        /* it holds */
	}
	return false;
}

void eq_fwd_pace_lost(struct eq_fwd_pace *p, int64_t now, bool fast)
{
	if (fast && p->found && now - p->since < EQ_FWD_FAST_HELD_MS) {
		if (p->slow_ms == 0u) {
			p->slow_ms = EQ_FWD_SLOW_MS;
		} else if (p->slow_ms < EQ_FWD_SLOW_MAX_MS) {
			p->slow_ms *= 2u;
		}
		p->slow_until = now + p->slow_ms;
	}
	p->found = false;
	p->awake = false;
	p->on_grid = false;
}

void eq_fwd_pace_closed(struct eq_fwd_pace *p)
{
	p->found = false;
	p->on_grid = false;
	p->cut = false;
}

bool eq_fwd_pace_off_grid(const struct eq_fwd_pace *p)
{
	return p->cut && !p->on_grid;
}

void eq_fwd_pace_broadcast(struct eq_fwd_pace *p)
{
	p->on_grid = true;
}

void eq_fwd_pace_awake(struct eq_fwd_pace *p)
{
	p->slow_until = 0;
	p->slow_ms = 0u;
	p->awake = true;
}

void eq_fwd_pace_burst(struct eq_fwd_pace *p, uint8_t seq, bool last,
		       const uint8_t data[8])
{
	p->cut = !last;
	p->on_grid = p->on_grid || last;
	if (seq == 1u && data[0] != RADIANT_ACT_OP_REQUEST_CONTROL &&
	    data[0] != RADIANT_ACT_OP_SET_ROLE) {
		eq_fwd_pace_awake(p);
	}
}

/* ── The member's listening lock ────────────────────────────────────────── */

static bool locked_to(const struct eq_fwd_lock *k, uint8_t slot)
{
	return k->devnum != 0u && slot != 0xFFu && k->slot == slot;
}

uint16_t eq_fwd_lock_devnum(const struct eq_fwd_lock *k, uint8_t slot,
			    uint16_t unlocked)
{
	return locked_to(k, slot) ? k->devnum : unlocked;
}

bool eq_fwd_lock_learn(struct eq_fwd_lock *k, uint8_t slot,
		       const struct radiant_act_proc *p, uint16_t devnum)
{
	/* only a page 32 of the primary's own slot: verified under its key
	 * (radiant_act_radiant_receive() answers nothing else with a
	 * procedure), so not a rear that merely transmits nearby */
	if (p == NULL || slot == 0xFFu || devnum == 0u || p->slot != slot ||
	    p->transport != RADIANT_ACT_TRANSPORT_RADIANT || !p->has_counter) {
		return false;
	}
	if (locked_to(k, slot) && k->devnum == devnum) {
		return false;
	}
	k->devnum = devnum;
	k->slot = slot;
	k->reserved = 0u;
	return true;
}

bool eq_fwd_lock_follow(struct eq_fwd_lock *k, uint8_t slot)
{
	if (k->devnum == 0u || locked_to(k, slot)) {
		return false;
	}
	memset(k, 0, sizeof(*k));
	k->slot = 0xFFu;
	return true;
}

/* ── Skipping a rear that is not the member's own (owner ruling 31) ─────── */

void eq_fwd_skip_init(struct eq_fwd_skip *s, int64_t now)
{
	memset(s, 0, sizeof(*s));
	s->slot = 0xFFu;
	s->since = now;
}

void eq_fwd_skip_start(struct eq_fwd_skip *s, int64_t now)
{
	s->since = now;
}

bool eq_fwd_skip_follow(struct eq_fwd_skip *s, uint8_t slot, int64_t now)
{
	bool had = s->n != 0u;

	if (slot == s->slot) {
		return false;
	}
	s->n = 0u;
	s->old = 0u;
	s->slot = slot;
	s->since = now;         /* grouped: its own rear gets its time */
	return had;
}

void eq_fwd_skip_clear(struct eq_fwd_skip *s)
{
	s->n = 0u;
	s->old = 0u;
}

enum eq_fwd_skip_do eq_fwd_skip_check(struct eq_fwd_skip *s,
				      const struct eq_fwd_lock *k,
				      uint8_t slot, int64_t now,
				      uint16_t tracked, int64_t *wait_ms)
{
	int64_t left;
	bool held = false;

	(void)eq_fwd_skip_follow(s, slot, now);
	if (slot == 0xFFu || locked_to(k, slot)) {
		s->n = 0u;              /* any rear, or the locked one only */
		*wait_ms = -1;
		return EQ_FWD_SKIP_NONE;
	}
	left = (tracked != 0u && tracked == s->old ? EQ_FWD_SKIP_OLD_MS
						   : EQ_FWD_SKIP_MS) -
	       (now - s->since);
	if (left > 0) {
		*wait_ms = left;
		return EQ_FWD_SKIP_NONE;
	}
	*wait_ms = EQ_FWD_SKIP_MS;
	if (tracked == 0u) {
		if (s->n == 0u) {
			return EQ_FWD_SKIP_NONE; /* searching for any rear */
		}
		/* every rear in reach skipped, its own perhaps among them (it
		 * may have been off, or out of reach, while it was tracked):
		 * start over rather than lock it out */
		s->n = 0u;
		s->since = now;
		return EQ_FWD_SKIP_AGAIN;
	}
	for (uint8_t i = 0u; i < s->n; i++) {
		held = held || s->dn[i] == tracked;
	}
	if (!held) {
		if (s->n == EQ_FWD_SKIP_MAX) {
			s->n = 0u;      /* a full cycle: start over */
		}
		s->dn[s->n++] = tracked;
	}
	s->since = now;
	return EQ_FWD_SKIP_NEXT;
}
