/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_link.c - see act_link.h.
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md);
 * no ANT+ document was read for it.
 */
#include <errno.h>
#include <string.h>

#include "act_link.h"

uint16_t act_link_period_for(uint8_t device_type, uint16_t fallback)
{
	switch (device_type) {
	case 0x73: /* dropper */
	case 0x74: /* suspension */
	case 0x67: /* gear changer */
		return RADIANT_ACT_PERIOD_STANDBY;
	case 0x63: /* brake */
	case 0x64: /* aero */
	case 0x65: /* tire */
	case 0x66: /* strength */
		return 4096u;
	case 0x62: /* fan */
		return 8192u;
	default:
		return fallback;
	}
}

/* The main record. */
static int write_main(struct act_link *l, const struct act_pairing *p)
{
	int rc = l->io.persist != NULL ? l->io.persist(l->io.user, p) : 0;

	l->unsaved = rc != 0;
	if (rc == 0) {
		l->stored_have = p->have_session;
		l->stored_session = p->session_id;
	}
	return rc;
}

static int persist(struct act_link *l)
{
	if (!l->p.valid && l->old.valid) {
		return 0; /* the record is the old pairing's until this one is confirmed */
	}
	return write_main(l, &l->p);
}

/* After a tagged answer: a flash write only when something changed. */
static void persist_changed(struct act_link *l)
{
	if (l->p.valid && (l->unsaved || l->stored_have != l->p.have_session ||
			   l->stored_session != l->p.session_id)) {
		(void)persist(l);
	}
}

/* The join is at the old slot: `ctl` is that slot's. */
static bool on_old(const struct act_link *l)
{
	return l->step >= ACT_STEP_OLD_RC;
}

/* The old pairing's record: the main one until a new pairing is stored
 * there, its own after that. */
static int persist_old(struct act_link *l)
{
	if (!l->p.valid) {
		return write_main(l, &l->old);
	}
	return l->io.persist_old != NULL ? l->io.persist_old(l->io.user, &l->old) : 0;
}

static void unqueue(struct act_link *l, uint32_t counter);

static void report(struct act_link *l, struct act_cmd *c, uint8_t state, uint8_t reason)
{
	bool final = state == RADIANT_ACT_STATE_NONE || radiant_act_state_terminal(state);

	if (final && c->sent) {
		/* Its queued copies go and a busy head of it is retired before
		 * the result is told: nothing of it reaches the radio after
		 * (a failed transfer event after a verified result would
		 * resend it, review d55671e7 finding 10). */
		unqueue(l, c->counter);
	}
	c->last_state = state;
	if (l->io.result != NULL) {
		l->io.result(l->io.user, c->tag, state, reason);
	}
	if (final) {
		c->used = false;
	}
}

/* ── The transmit queue ─────────────────────────────────────────────────── */

static struct act_item *head(struct act_link *l)
{
	return l->q_n != 0u ? &l->q[l->q_head] : NULL;
}

static void pop(struct act_link *l)
{
	if (l->q_n != 0u) {
		l->q_head = (uint8_t)((l->q_head + 1u) % ACT_LINK_QUEUE);
		l->q_n--;
	}
	l->head_retired = false;
}

static int enqueue(struct act_link *l, uint8_t kind, const uint8_t *data, uint8_t len,
		   uint32_t counter)
{
	struct act_item *it;

	if (l->q_n == ACT_LINK_QUEUE) {
		l->n.dropped++;
		return -ENOMEM;
	}
	it = &l->q[(l->q_head + l->q_n) % ACT_LINK_QUEUE];
	it->kind = kind;
	it->len = len;
	memcpy(it->data, data, len);
	it->counter = counter;
	l->q_n++;
	return 0;
}

/* Past the age a page 32 burst can say (2.52 s, RADIANT_ACT_MAX_AGE_SO_FAR):
 * the controller's own bound for a retransmission or a resend. */
static bool past_age(int64_t now, int64_t t0)
{
	int64_t d = now - t0;

	return d > 0 && radiant_act_age_so_far_byte(d > 0x7FFFFFFF ? 0x7FFFFFFFu : (uint32_t)d) >=
				RADIANT_ACT_MAX_AGE_SO_FAR;
}

/* The command of this link sent under `counter`, or NULL. */
static struct act_cmd *cmd_of(struct act_link *l, uint32_t counter)
{
	for (uint8_t i = 0; i < ACT_LINK_CMDS; i++) {
		struct act_cmd *c = &l->cmds[i];

		if (c->used && c->sent && c->counter == counter) {
			return c;
		}
	}
	return NULL;
}

/* Drop the queued copies of `counter`'s burst. The head while `busy` is the
 * radio's (act_link_sent() ends it), so it stays. */
static void unqueue(struct act_link *l, uint32_t counter)
{
	uint8_t keep = 0u;

	for (uint8_t i = 0; i < l->q_n; i++) {
		const struct act_item *it = &l->q[(l->q_head + i) % ACT_LINK_QUEUE];

		if (i == 0u && l->busy && it->kind == ACT_ITEM_COMMAND &&
		    it->counter == counter) {
			l->head_retired = true; /* never sent again */
		}
		if ((i == 0u && l->busy) || it->kind != ACT_ITEM_COMMAND ||
		    it->counter != counter) {
			if (keep != i) {
				l->q[(l->q_head + keep) % ACT_LINK_QUEUE] = *it;
			}
			keep++;
		} else {
			l->n.unqueued++;
		}
	}
	l->q_n = keep;
}

/* Whether the controller holds a final result for `counter`: nothing of
 * that command reaches the radio any more. */
static bool ended(const struct act_link *l, uint32_t counter)
{
	for (size_t k = 0; k < RADIANT_ACT_CTL_PROCS; k++) {
		const struct radiant_act_ctl_proc *p = &l->ctl.procs[k];

		if (p->used && p->counter == counter && p->has_result &&
		    radiant_act_state_terminal(p->state)) {
			return true;
		}
	}
	return false;
}

/* A page 32 burst, at the moment it goes to the radio: built again with its
 * age so far from the controller (whose t0 is the command's own enqueue
 * time, act_link_command()), or dropped - retired, held, or past the age a
 * burst can say. Never handed over with the age it had when it was queued.
 * A raw burst (act_link_send_raw(), the fan sink's) goes by the same rule:
 * its command is the controller's, so its age so far is the controller's
 * too. A counter the controller already has a final result for is dropped,
 * a raw burst's (its owner hears the result; the link does not track it)
 * and a tracked command's alike: nothing of a command reaches the radio
 * after its result. */
static bool refresh(struct act_link *l, struct act_item *it)
{
	if (it->kind == ACT_ITEM_ASK) {
		/* an ask: the true age, past 2.52 s too (radiant_act_ctl_ask()) */
		return l->ctl_ready &&
		       radiant_act_ctl_ask_burst(&l->ctl, l->now, it->counter, it->data) == 0;
	}
	return l->ctl_ready && !ended(l, it->counter) &&
	       radiant_act_ctl_retransmit(&l->ctl, l->now, it->counter, it->data) == 0;
}

/* The channel period: how long a slot is away at the most. */
static int64_t period_ms(const struct act_link *l)
{
	return l->p.period != 0u ? (int64_t)l->p.period * 1000 / 32768 : 250;
}

static void pump(struct act_link *l)
{
	struct act_item *it;
	int rc;

	while (!l->busy && (it = head(l)) != NULL) {
		if ((it->kind == ACT_ITEM_COMMAND || it->kind == ACT_ITEM_RAW ||
		     it->kind == ACT_ITEM_ASK) &&
		    !refresh(l, it)) {
			l->n.unqueued++;
			pop(l);
			continue;
		}
		if (it->kind == ACT_ITEM_COMMAND && l->now < l->retry_at) {
			return; /* the last one failed unheard: not in a spin */
		}
		rc = it->len == 24u ? l->io.send_burst(l->io.user, it->data)
				    : l->io.send_frame(l->io.user, it->data);
		if (rc == 0) {
			l->busy = true;
			l->head_first = false;
			l->heard = false;
			l->t_handed = l->now;
			l->retry_at = 0;
			if (it->kind == ACT_ITEM_COMMAND) {
				struct act_cmd *c = cmd_of(l, it->counter);

				if (c != NULL) {
					/* until its transfer says otherwise */
					l->head_first = !c->ever_sent;
					c->ever_sent = true;
				}
			}
		}
		return;
	}
}

/* ── The controller's hooks ─────────────────────────────────────────────── */

/* The counter block's end, stored before the controller uses a counter of
 * it: a failure refuses the command (radiant_act_ctl_command() -EIO), and
 * the record keeps the end that is stored. */
static int ctl_persist(void *user, uint32_t end)
{
	struct act_link *l = user;
	struct act_pairing *p = on_old(l) ? &l->old : &l->p;
	uint32_t was = p->counter_end;
	int rc;

	p->counter_end = end;
	rc = on_old(l) ? persist_old(l) : persist(l);
	if (rc != 0) {
		p->counter_end = was;
	}
	return rc;
}

static const struct radiant_act_ctl_proc *proc_of(const struct act_link *l, uint32_t counter)
{
	for (size_t k = 0; k < RADIANT_ACT_CTL_PROCS; k++) {
		if (l->ctl.procs[k].used && l->ctl.procs[k].counter == counter) {
			return &l->ctl.procs[k];
		}
	}
	return NULL;
}

/* The controller holds the command: refused *stale session* and not yet
 * resent or answered (with page 48's id a candidate until a tagged answer
 * confirms it, it is held until then and its retransmissions refused). */
static bool held(const struct act_link *l, const struct act_cmd *c)
{
	const struct radiant_act_ctl_proc *p = c->sent ? proc_of(l, c->counter) : NULL;

	return p != NULL && p->outstanding && p->stale && !p->has_result;
}

static void ctl_send(void *user, const uint8_t burst[24], uint32_t counter)
{
	struct act_link *l = user;

	l->n.resends++;
	/* A held command asked again under its own counter (its id was the
	 * confirmed one after all): idempotent, so it goes as it is. */
	for (uint8_t i = 0; i < ACT_LINK_CMDS; i++) {
		struct act_cmd *c = &l->cmds[i];

		if (c->used && c->sent && c->counter == counter) {
			if (enqueue(l, ACT_ITEM_COMMAND, burst, 24u, counter) == 0) {
				c->t_sent = l->now;
				c->t_held = 0;
			}
			return;
		}
	}
	if (l->step_out && l->step_counter == counter) {
		(void)enqueue(l, ACT_ITEM_COMMAND, burst, 24u, counter);
		return;
	}
	/* A resend under a new id and counter. Not sent from here: a new id
	 * sent this link back to Request Control (new_session()), and a
	 * command before it is refused again. restale() marks the command
	 * unsent instead; send_waiting() issues it after the join. */
}

/* The controller of `p`'s slot, in place of the one before. */
static void ctl_start(struct act_link *l, const struct act_pairing *p)
{
	const struct radiant_act_ctl_io io = {
		.user = l, .persist = ctl_persist, .send = ctl_send,
	};

	if (l->ctl_ready) {
		radiant_act_ctl_destroy(&l->ctl);
	}
	/* Nothing queued under the one before goes out; a burst the radio has
	 * is not sent again. */
	l->q_n = l->busy ? 1u : 0u;
	l->head_retired = l->busy;
	l->retry_at = 0;
	l->step_out = false;
	radiant_act_ctl_init(&l->ctl, p->k_slot, p->slot, p->device_type, p->devnum,
			     p->counter_end, &io);
	if (p->have_session) {
		(void)radiant_act_ctl_set_session(&l->ctl, p->session_id);
	}
	l->ctl_ready = true;
}

/* A command ends with no state heard: unknown if a burst of it went on the
 * air, or is in the radio's hands (it may have run unheard), lost if none did. Its queued
 * copies go first: nothing of it reaches the radio after this report. */
static void give_up(struct act_link *l, struct act_cmd *c)
{
	if (c->sent) {
		unqueue(l, c->counter);
	}
	if (c->ever_sent) {
		l->n.no_answer++;
		report(l, c, RADIANT_ACT_STATE_NONE, ACT_LINK_UNANSWERED);
	} else {
		l->n.not_sent++;
		report(l, c, RADIANT_ACT_STATE_NONE, ACT_LINK_NOT_SENT);
	}
}

void act_link_init(struct act_link *l, const struct act_link_io *io,
		   const struct act_pairing *restored, const struct act_pairing *old)
{
	memset(l, 0, sizeof(*l));
	l->io = *io;
	l->last_state = RADIANT_ACT_STATE_NONE;
	l->p.version = ACT_PAIRING_VERSION;
	if (restored != NULL && restored->version == ACT_PAIRING_VERSION && restored->valid) {
		l->p = *restored;
		l->stored_have = l->p.have_session;
		l->stored_session = l->p.session_id;
		ctl_start(l, &l->p);
		l->state = ACT_READY;
		l->step = ACT_STEP_DONE;
		if (!l->p.have_session || !l->p.role_set) {
			/* the first page 48 sets it; Request Control follows,
			 * and the role a restart cut off */
			l->step = ACT_STEP_RC;
		}
		if (old != NULL && old->version == ACT_PAIRING_VERSION && old->valid) {
			/* a restart cut the removal off: the join again */
			l->old = *old;
			l->step = ACT_STEP_RC;
			l->state = ACT_JOINING;
		}
	}
}

/* The link torn down; `stored` keeps the stored records as they are. */
static void teardown(struct act_link *l, bool stored)
{
	struct act_cmd gone[ACT_LINK_CMDS];

	/* The commands are detached before the link is torn down and reported
	 * after it: a result callback that asks for a command again finds the
	 * link unpaired (-ENOTCONN), never a command table being emptied (a
	 * command taken there would outlive the pairing it was made for). */
	memcpy(gone, l->cmds, sizeof(gone));
	memset(l->cmds, 0, sizeof(l->cmds));
	if (l->ctl_ready) {
		radiant_act_ctl_destroy(&l->ctl);
	}
	memset(&l->p, 0, sizeof(l->p));
	l->p.version = ACT_PAIRING_VERSION;
	memset(&l->old, 0, sizeof(l->old));
	l->ctl_ready = false;
	l->state = ACT_UNPAIRED;
	l->step = ACT_STEP_RC;
	l->step_out = false;
	l->q_n = 0u;
	l->head_retired = false;
	l->busy = false;
	l->retry_at = 0;
#if defined(CONFIG_RADIANT_SEC_X25519)
	l->pairer_on = false;
	l->pairer_reply_out = false;
#endif
	if (!stored) {
		(void)persist(l);
		if (l->io.persist_old != NULL) {
			(void)l->io.persist_old(l->io.user, &l->old);
		}
	}
	for (uint8_t i = 0; i < ACT_LINK_CMDS; i++) {
		if (gone[i].used) {
			give_up(l, &gone[i]); /* its queue went with the link */
		}
	}
	memset(gone, 0, sizeof(gone));
}

void act_link_forget(struct act_link *l)
{
	teardown(l, false);
}

/* ── Sending ────────────────────────────────────────────────────────────── */

/* `t0`: when the body was asked for - its age runs from there, through a
 * rejoin's resend too. */
static int send_body(struct act_link *l, int64_t t0, const uint8_t *body, size_t len,
		     uint32_t *counter)
{
	uint8_t burst[24];
	int rc = radiant_act_ctl_command(&l->ctl, t0, body, len, ACT_LINK_MAX_AGE_CODE,
					 burst, counter);

	if (rc == 0) {
		l->n.commands++;
		rc = enqueue(l, ACT_ITEM_COMMAND, burst, 24u, *counter);
	}
	return rc;
}

static void ask_session(struct act_link *l, int64_t now)
{
	struct radiant_act_p70 r = {
		.command_type = 1u,
		.serial = 0xFFFFu,
		.descriptor_1 = 0xFFu,
		.descriptor_2 = 0xFFu,
		.page = RADIANT_ACT_PAGE_DISCOVERY,
		.times = 2u,
	};
	uint8_t frame[8];

	if (l->asked_session_t != 0 && now - l->asked_session_t < ACT_LINK_SESSION_ASK_MS) {
		return;
	}
	if (radiant_act_p70_encode(&r, frame) == 0 &&
	    enqueue(l, ACT_ITEM_FRAME, frame, 8u, 0u) == 0) {
		l->asked_session_t = now;
		l->n.session_asks++;
	}
}

/* Ready to command: joined, with a session and control under it. */
static bool can_send(const struct act_link *l)
{
	return l->state == ACT_READY && l->step == ACT_STEP_DONE && l->ctl_ready &&
	       l->ctl.have_session;
}

static void send_waiting(struct act_link *l, int64_t now)
{
	for (uint8_t i = 0; i < ACT_LINK_CMDS && can_send(l); i++) {
		struct act_cmd *c = &l->cmds[i];
		int rc;

		if (!c->used || c->sent || past_age(now, c->t_enq)) {
			continue; /* too old to go: act_link_tick() ends it */
		}
		rc = send_body(l, c->t_enq, c->body, c->len, &c->counter);
		if (rc == 0) {
			/* ever_sent once the radio takes it (pump()) */
			c->sent = true;
			c->t_sent = now;
			c->t_held = 0;
		} else if (rc != -ENOMEM) {
			/* -EIO: the counter block could not be stored (or the
			 * counter ran out): it never goes out */
			give_up(l, c);
		}
	}
}

int act_link_command(struct act_link *l, int64_t now, const uint8_t *body, size_t len,
		     uint32_t tag)
{
	struct act_cmd *c = NULL;

	l->now = now;
	if (body == NULL || len == 0u || len > RADIANT_ACT_BODY_MAX) {
		return -EINVAL;
	}
	if (!l->p.valid || !l->ctl_ready ||
	    (l->state != ACT_READY && l->state != ACT_JOINING)) {
		return -ENOTCONN;
	}
	for (uint8_t i = 0; i < ACT_LINK_CMDS && c == NULL; i++) {
		if (!l->cmds[i].used) {
			c = &l->cmds[i];
		}
	}
	if (c == NULL) {
		return -EBUSY;
	}
	memset(c, 0, sizeof(*c));
	c->used = true;
	c->tag = tag;
	c->len = (uint8_t)len;
	memcpy(c->body, body, len);
	c->last_state = RADIANT_ACT_STATE_NONE;
	c->t_sent = now;
	c->t_enq = now;
	if (!l->ctl.have_session) {
		ask_session(l, now);
	}
	send_waiting(l, now);
	pump(l);
	return 0;
}

/* ── The slot before (28.1.6, pairing again) ────────────────────────────── */

/* The old slot asks for control and removes itself, under its own key: only
 * the holder of that key can, so a slot the component has since given to
 * another is never touched. */
static void old_start(struct act_link *l, int64_t now)
{
	if (l->p.have_session) {
		l->old.have_session = 1u;
		l->old.session_id = l->p.session_id;
	}
	ctl_start(l, &l->old);
	l->step = ACT_STEP_OLD_RC;
	l->old_t = now;
}

static void old_drop(struct act_link *l)
{
	memset(&l->old, 0, sizeof(l->old));
	(void)persist_old(l);
}

/* The new slot is confirmed (its Request Control completed): it is stored,
 * the old one beside it, and the old one's removal begins, ahead of Set
 * Controller Role, which counts the slots left. False: nothing to remove. */
static bool old_after_new(struct act_link *l, int64_t now)
{
	if (!l->old.valid) {
		return false;
	}
	l->p.valid = 1u;
	if (persist(l) != 0) {
		/* the old one is what a restart comes back to: it stays */
		memset(&l->old, 0, sizeof(l->old));
		l->n.old_left++;
		return false;
	}
	if (l->old.devnum != l->p.devnum || l->old.slot == l->p.slot) {
		old_drop(l); /* another component, or the slot was given anew */
		return false;
	}
	(void)persist_old(l);
	old_start(l, now);
	return true;
}

/* The old slot's part ended: `gone` it is removed, else refused or no
 * answer. */
static void old_end(struct act_link *l, int64_t now, bool gone)
{
	if (gone) {
		l->n.old_removed++;
	}
	if (!l->p.valid) {
		/* ahead of the pairing, for room: on with the window. Not gone,
		 * it is still what a failure goes back to; a window that still
		 * shows no room then ends the pairing. */
		if (gone) {
			old_drop(l);
		}
		radiant_act_ctl_destroy(&l->ctl);
		l->ctl_ready = false;
		l->q_n = l->busy ? 1u : 0u;
		l->head_retired = l->busy;
		l->step = ACT_STEP_RC;
		l->step_out = false;
#if defined(CONFIG_RADIANT_SEC_X25519)
		l->pairer.started_ms = now; /* its 30 s, from here */
#endif
		return;
	}
	if (!gone) {
		l->n.old_left++;
	}
	old_drop(l);
	/* The new slot asks for control again: the removal drew a new
	 * broadcast root (28.2.5), which the answer to it brings. */
	ctl_start(l, &l->p);
	l->step = ACT_STEP_RC;
#if defined(CONFIG_RADIANT_SEC_X25519)
	if (gone && l->pairer_on) {
		l->pairer.root.have = false;
		l->pairer.root_have = 0u;
	}
#endif
}

static void old_result(struct act_link *l, int64_t now, uint8_t state, uint8_t reason)
{
	l->step_out = false;
	if (state == RADIANT_ACT_EXPIRED ||
	    (state == RADIANT_ACT_REJECTED && reason == RADIANT_ACT_R_STALE_SESSION)) {
		l->step = ACT_STEP_OLD_RC; /* it did not run: again */
	} else if (state == RADIANT_ACT_COMPLETED && l->step == ACT_STEP_OLD_RC) {
		l->step = ACT_STEP_OLD_REMOVE;
	} else {
		old_end(l, now, state == RADIANT_ACT_COMPLETED);
	}
}

/* The pairing under way failed: back to the one before, or none. */
static void pairing_failed(struct act_link *l, uint8_t reason)
{
	l->pair_failed = true;
	l->pair_reason = reason;
#if defined(CONFIG_RADIANT_SEC_X25519)
	l->pairer_on = false;
	l->pairer_reply_out = false;
#endif
	if (!l->old.valid) {
		l->state = ACT_FAILED;
		return;
	}
	if (l->p.have_session) {
		l->old.have_session = 1u;
		l->old.session_id = l->p.session_id;
	}
	l->p = l->old;
	memset(&l->old, 0, sizeof(l->old));
	ctl_start(l, &l->p);
	l->state = ACT_READY;
	l->step = ACT_STEP_RC;
}

/* ── The join ───────────────────────────────────────────────────────────── */

static void join_step(struct act_link *l, int64_t now)
{
	uint8_t body[4];
	size_t len;

	if (on_old(l) && now - l->old_t >= ACT_LINK_OLD_MS) {
		old_end(l, now, false); /* no answer: it may have run */
		return;
	}
	if (l->step_out) {
		if (now - l->step_t < ACT_LINK_STEP_MS) {
			return;
		}
		l->step_out = false; /* no answer in its whole age: ask again */
	}
	if (l->step == ACT_STEP_DONE) {
		return;
	}
	if (!l->ctl.have_session) {
		ask_session(l, now);
		return;
	}
	if (l->step == ACT_STEP_RC || l->step == ACT_STEP_OLD_RC) {
		body[0] = RADIANT_ACT_OP_REQUEST_CONTROL;
		body[1] = 0xFFu; /* no control description */
		body[2] = 0xFDu; /* no battery: a mains or USB dongle */
		body[3] = 0xFFu;
		len = 4u;
#if defined(CONFIG_RADIANT_SEC_X25519)
		if (l->pairer_on && !on_old(l)) {
			radiant_act_pairer_request_sent(&l->pairer, now, l->ctl.session_id,
							l->ctl.counter);
		}
#endif
	} else if (l->step == ACT_STEP_OLD_REMOVE) {
		body[0] = RADIANT_ACT_OP_REMOVE_CONTROLLER;
		body[1] = l->old.slot;
		len = 2u;
	} else {
		body[0] = RADIANT_ACT_OP_SET_ROLE;
		body[1] = l->p.slot;
		body[2] = l->p.role;
		len = 3u;
	}
	if (send_body(l, now, body, len, &l->step_counter) == 0) {
		l->step_out = true;
		l->step_t = now;
	}
}

static void joined(struct act_link *l, int64_t now)
{
	l->step = ACT_STEP_DONE;
	l->state = ACT_READY;
	l->p.version = ACT_PAIRING_VERSION;
	l->unsaved = l->unsaved || l->p.valid == 0u;
	l->p.valid = 1u;
	persist_changed(l);
	send_waiting(l, now);
}

static void join_result(struct act_link *l, int64_t now, uint8_t state, uint8_t reason)
{
	if (on_old(l)) {
		old_result(l, now, state, reason);
		return;
	}
	l->step_out = false;
	if (l->step == ACT_STEP_RC) {
#if defined(CONFIG_RADIANT_SEC_X25519)
		if (!l->first_rc_answered && l->pairer_on) {
			/* Any verified answer confirms the slot (28.1.6). */
			radiant_act_pairer_answered(&l->pairer, true);
		}
#endif
		l->first_rc_answered = true;
		if (state != RADIANT_ACT_COMPLETED) {
			if (!l->p.valid && state != RADIANT_ACT_EXPIRED) {
				pairing_failed(l, reason);
				return;
			}
			/* a paired slot refused (blocked: another holds the
			 * configuration), or one that came too late (the
			 * slot is confirmed all the same): asked again after
			 * ACT_LINK_STEP_MS */
			l->step_out = true;
			l->step_t = now;
			return;
		}
		if (old_after_new(l, now)) {
			return;
		}
		if (l->p.role_set || l->p.role == RADIANT_ACT_ROLE_CONFIG_APP) {
			joined(l, now);
		} else {
			l->step = ACT_STEP_ROLE;
		}
		return;
	}
	/* Set Controller Role: done either way; a refusal keeps the window's
	 * role (configuration app), which is said in the result count. */
	l->unsaved = true;
	if (state == RADIANT_ACT_COMPLETED) {
		l->p.role_set = 1u;
	} else {
		l->n.refused++;
		l->p.role_set = 1u; /* not asked again at every session */
		l->p.role = RADIANT_ACT_ROLE_CONFIG_APP;
	}
	joined(l, now);
}

/* ── Pairing ────────────────────────────────────────────────────────────── */

#if defined(CONFIG_RADIANT_SEC_X25519)

static void keep_root(void *user, const struct radiant_act_root *root)
{
	struct act_link *l = user;

	l->p.has_root = root->have;
	l->p.w = root->w;
	l->p.generation = root->generation;
	memcpy(l->p.k_bcast, root->k_bcast, sizeof(l->p.k_bcast));
	if (l->p.valid) {
		(void)persist(l);
	}
}

int act_link_pair(struct act_link *l, int64_t now, uint8_t kind, const uint8_t scalar[32],
		  uint8_t device_type, uint16_t period, uint8_t role)
{
	const struct radiant_act_pairer_io pio = { .user = l, .persist_root = keep_root };
	/* The pairing in use, or the one an attempt under way set aside. The
	 * stored records stay: a restart comes back to it. */
	struct act_pairing old = l->p.valid ? l->p : l->old;
	int rc;

	teardown(l, old.valid);
	l->old = old;
	memset(&old, 0, sizeof(old));
	l->old_tried = false;
	l->pair_failed = false;
	l->pair_reason = RADIANT_ACT_R_NONE;
	rc = radiant_act_pairer_init(&l->pairer, now, RADIANT_ACT_WINDOW_APP, kind, scalar,
				     NULL, &pio);
	if (rc != 0) {
		pairing_failed(l, RADIANT_ACT_R_NONE);
		return rc;
	}
	l->p.kind = kind;
	l->p.device_type = device_type;
	l->p.period = period;
	l->p.role = role;
	l->pairer_on = true;
	l->pairer_reply_out = false;
	l->first_rc_answered = false;
	l->state = ACT_PAIRING;
	return 0;
}

bool act_link_candidate(struct act_link *l, int64_t now, uint16_t devnum)
{
	if (!l->pairer_on || l->state != ACT_PAIRING) {
		return false;
	}
	if (!radiant_act_pairer_candidate(&l->pairer, now, devnum)) {
		return false;
	}
	l->p.devnum = devnum;
	l->p.have_session = 0u;
	return true;
}

/* Page 60 frame 0 offering the window this pairer wants, for its kind (or
 * with room 0: the pairer then ends on *table full*). Another page 60
 * frame - a key frame, or the window of another kind or role - does not
 * name the candidate: the pairer leaves a candidate whose window is another
 * one at once, and one that shows none after 2.5 s, and that would exclude
 * the channel's only master for the rest of the attempt even if the app
 * window opened next. */
static bool window_offered(const struct act_link *l, const uint8_t data[8], uint8_t *room)
{
	struct radiant_act_pair_decoded fr;

	if (data[0] != RADIANT_ACT_PAGE_PAIRING) {
		return false;
	}
	radiant_act_pair_decode(data, &fr);
	*room = fr.beacon.room;
	return fr.frame == RADIANT_ACT_PF_BEACON && fr.beacon.window == l->pairer.window &&
	       (l->pairer.kind == 0u || fr.beacon.kind == l->pairer.kind);
}

/* The window shows no room, and removing the old slot makes some (28.1.6). A
 * gear changer keeps room by role (12.20): there it might make none, and the
 * working link would be gone for nothing, so it stays. */
static bool old_first(const struct act_link *l, uint16_t devnum, uint8_t room)
{
	return room == 0u && l->old.valid && !l->old_tried && l->old.devnum == devnum &&
	       l->old.kind != RADIANT_ACT_KIND_GEAR_CHANGER;
}

static void pairer_state(struct act_link *l, enum radiant_act_pair_state st)
{
	if (st == RADIANT_ACT_PAIRER_FAILED || st == RADIANT_ACT_PAIRER_TABLE_FULL) {
		l->pairer_on = false;
		if (l->state == ACT_PAIRING || l->state == ACT_JOINING) {
			pairing_failed(l, st == RADIANT_ACT_PAIRER_TABLE_FULL
						  ? RADIANT_ACT_R_CONTROLLERS_FULL
						  : RADIANT_ACT_R_NONE);
		}
		return;
	}
	if (st == RADIANT_ACT_PAIRER_CONFIRMING && l->state == ACT_PAIRING) {
		memcpy(l->p.k_slot, l->pairer.k_slot, sizeof(l->p.k_slot));
		l->p.slot = l->pairer.slot;
		l->p.counter_end = 0u;
		l->p.role_set = 0u;
		ctl_start(l, &l->p);
		l->step = ACT_STEP_RC;
		l->state = ACT_JOINING;
	}
}

#endif /* CONFIG_RADIANT_SEC_X25519 */

/* ── Hearing the component ──────────────────────────────────────────────── */

/* After radiant_act_ctl_hear(): a command whose result the controller now
 * holds and this link has not reported (a new session failed it with
 * *restart*). */
static void sweep(struct act_link *l)
{
	for (uint8_t i = 0; i < ACT_LINK_CMDS; i++) {
		struct act_cmd *c = &l->cmds[i];
		uint8_t state;
		uint8_t reason;

		if (!c->used || !c->sent ||
		    !radiant_act_ctl_result(&l->ctl, c->counter, &state, &reason) ||
		    state == c->last_state) {
			continue;
		}
		if (reason == RADIANT_ACT_R_RESTART && state == RADIANT_ACT_FAILED) {
			l->n.restarts++;
		}
		report(l, c, state, reason);
	}
}

/* A command the component refused *stale session* (it never ran) whose
 * proc the controller retired for a resend: send it again, as a new
 * command, once control is asked for under the new session. */
static bool counter_taken(const struct act_link *l, uint32_t counter)
{
	for (uint8_t i = 0; i < ACT_LINK_CMDS; i++) {
		if (l->cmds[i].used && l->cmds[i].sent && l->cmds[i].counter == counter) {
			return true;
		}
	}
	return false;
}

/* With the controller shared the resend went out (the other owner's io):
 * follow it to its new counter, the newest outstanding proc of the same
 * body no command of this link holds. */
static bool follow_resend(struct act_link *l, struct act_cmd *c)
{
	const struct radiant_act_ctl_proc *best = NULL;

	for (size_t k = 0; k < RADIANT_ACT_CTL_PROCS; k++) {
		const struct radiant_act_ctl_proc *p = &l->ctl.procs[k];

		if (p->used && p->outstanding && !p->has_result && p->body_len == c->len &&
		    memcmp(p->body, c->body, c->len) == 0 && !counter_taken(l, p->counter) &&
		    (best == NULL || p->serial > best->serial)) {
			best = p;
		}
	}
	if (best == NULL) {
		return false;
	}
	c->counter = best->counter;
	return true;
}

static void restale(struct act_link *l)
{
	for (uint8_t i = 0; i < ACT_LINK_CMDS; i++) {
		struct act_cmd *c = &l->cmds[i];

		if (!c->used || !c->sent) {
			continue;
		}
		for (size_t k = 0; k < RADIANT_ACT_CTL_PROCS; k++) {
			const struct radiant_act_ctl_proc *p = &l->ctl.procs[k];

			if (p->used && p->counter == c->counter && !p->outstanding &&
			    !p->has_result && !p->stale) {
				if (!l->ctl_shared || !follow_resend(l, c)) {
					c->sent = false;
					c->counter = 0u;
					c->t_sent = l->now; /* its wait for the join */
				}
				break;
			}
		}
	}
}

int act_link_send_raw(struct act_link *l, const uint8_t burst[24])
{
	struct radiant_act_cmd_head h;
	bool first = l->q_n == 0u;
	int rc;

	/* its counter, to rebuild it at the hand-off (refresh_raw()); one
	 * that does not decode is never handed over */
	if (radiant_act_cmd_decode(burst, 24u, &h) != 0) {
		h.counter = 0u;
	} else {
		/* A copy still waiting for the radio (it takes none while the
		 * channel searches past reach of its old slots) goes with its
		 * age at that moment: a second one would only repeat it. */
		for (uint8_t i = l->busy ? 1u : 0u; i < l->q_n; i++) {
			const struct act_item *it = &l->q[(l->q_head + i) % ACT_LINK_QUEUE];

			if (it->kind == ACT_ITEM_RAW && it->counter == h.counter) {
				if (i == 0u) {
					pump(l);
				}
				return 0;
			}
		}
	}
	rc = enqueue(l, ACT_ITEM_RAW, burst, 24u, h.counter);

	/* Offered at once only when it is the head: a command queued ahead
	 * of it is checked against its age at the time of an act_link_*()
	 * call that knows the time (l->now may be a poll old here). This
	 * burst is rebuilt at l->now: act_ctrl's fan sink runs in the poll
	 * whose act_link_tick() set it. */
	if (first) {
		pump(l);
	}
	return rc;
}

void act_link_ctl_shared(struct act_link *l, bool shared)
{
	l->ctl_shared = shared;
}

static void new_session(struct act_link *l, uint32_t sid)
{
	/* Stored once an answer has confirmed it (act_link_hear()): page 48 has
	 * no tag, and each forged one would cost a flash write. */
	l->p.have_session = 1u;
	l->p.session_id = sid;
	if (l->state == ACT_READY) {
		/* A new session has no control session for this slot: Request
		 * Control again before any command (the core refuses one
		 * *stale session*). Set Controller Role is kept in the slot. */
		l->step = ACT_STEP_RC;
		l->step_out = false;
	}
}

void act_link_hear(struct act_link *l, int64_t now, uint16_t devnum, const uint8_t *data,
		   size_t len)
{
	uint32_t counter;

	l->now = now;
	if (len < 8u || (l->p.devnum != 0u && devnum != l->p.devnum)) {
		return;
	}
	/* The channel tracks it: a command waiting to go again goes now. */
	l->heard = true;
	l->retry_at = 0;
	if (data[0] == RADIANT_ACT_PAGE_DISCOVERY && len == 8u) {
		struct radiant_act_p48 p48;

		if (radiant_act_p48_decode(data, &p48) == 0 &&
		    (!l->p.have_session || p48.session_id != l->p.session_id)) {
			new_session(l, p48.session_id);
		}
	}
#if defined(CONFIG_RADIANT_SEC_X25519)
	if (l->pairer_on && len == 8u && !on_old(l)) {
		uint8_t room;

		if (l->state == ACT_PAIRING && l->pairer.state == RADIANT_ACT_PAIRER_SEARCHING &&
		    window_offered(l, data, &room)) {
			if (old_first(l, devnum, room)) {
				l->old_tried = true;
				old_start(l, now);
			} else {
				/* The channel already tracks this master: the
				 * frame 0 that offers the window names it, and
				 * the pairer matches it on this same frame. */
				(void)act_link_candidate(l, now, devnum);
			}
		}
		pairer_state(l, radiant_act_pairer_hear(&l->pairer, now, devnum, data));
	}
#endif
	if (l->ctl_ready &&
	    (l->io.hear_ctl != NULL ? l->io.hear_ctl(l->io.user, now, data, len, &counter)
				    : radiant_act_ctl_hear(&l->ctl, now, data, len, &counter)) == 1) {
		uint8_t state = RADIANT_ACT_STATE_NONE;
		uint8_t reason = 0u;

		(void)radiant_act_ctl_result(&l->ctl, counter, &state, &reason);
		if (!on_old(l)) {
			persist_changed(l);
		}
		l->n.results++;
		l->last_state = state;
		l->last_reason = reason;
		if (radiant_act_state_terminal(state) && state != RADIANT_ACT_COMPLETED) {
			l->n.refused++;
		}
		if (l->step_out && counter == l->step_counter) {
			if (radiant_act_state_terminal(state)) {
				unqueue(l, counter); /* finding 10, as report() */
				join_result(l, now, state, reason);
			}
		} else {
			for (uint8_t i = 0; i < ACT_LINK_CMDS; i++) {
				struct act_cmd *c = &l->cmds[i];

				if (!c->used || !c->sent || c->counter != counter ||
				    state == c->last_state) {
					continue;
				}
				c->t_sent = now;
				c->t_held = 0;
				if (state == RADIANT_ACT_REJECTED &&
				    reason == RADIANT_ACT_R_STALE_SESSION && !c->rejoined &&
				    l->state == ACT_READY) {
					/* Tagged, so the component's: no control
					 * session for this slot under this id (a
					 * restored pairing, or a component that
					 * lost it). It never ran: Request Control
					 * again, then the command once more. */
					c->rejoined = true;
					unqueue(l, c->counter);
					c->sent = false;
					c->counter = 0u;
					l->n.rejoins++;
					l->step = ACT_STEP_RC;
					l->step_out = false;
					continue;
				}
				report(l, c, state, reason);
			}
		}
	}
	if (l->ctl_ready) {
		restale(l);
		sweep(l);
	}
#if defined(CONFIG_RADIANT_SEC_X25519)
	if (l->pairer_on && !l->pairer_reply_out) {
		uint8_t frame[8];

		/* The pairer's next page 61 frame, for the reply slot of the
		 * message just heard. */
		if (radiant_act_pairer_next_reply(&l->pairer, frame) &&
		    enqueue(l, ACT_ITEM_PAIR, frame, 8u, 0u) == 0) {
			l->pairer_reply_out = true;
		}
	}
#endif
	pump(l);
}

static void ended_transfer(struct act_link *l, int64_t now, bool ok, bool on_air)
{
	struct act_item *it = head(l);

	l->now = now;
	if (!l->busy || it == NULL) {
		return;
	}
	l->busy = false;
	if (ok) {
		l->n.frames++;
	} else {
		l->n.failed++;
	}
	if (!on_air && it->kind == ACT_ITEM_COMMAND && l->head_first) {
		struct act_cmd *c = cmd_of(l, it->counter);

		if (c != NULL) {
			c->ever_sent = false; /* it cannot have run */
		}
	}
	if (!ok && !l->heard) {
		/* Failed with nothing heard since: the channel may be
		 * searching, where a transfer can end the moment it is handed
		 * over. One attempt a period, so the search gets the radio
		 * between them; hearing the component ends the wait. */
		l->retry_at = l->t_handed + period_ms(l);
	}
	switch (it->kind) {
	case ACT_ITEM_PAIR:
#if defined(CONFIG_RADIANT_SEC_X25519)
		radiant_act_pairer_acked(&l->pairer, now, ok);
		l->pairer_reply_out = false;
#endif
		pop(l);
		break;
	case ACT_ITEM_COMMAND:
		/* Not acknowledged: the same counter again with its age so far
		 * (a repeat is answered, never run twice), until 2.52 s. A
		 * command the controller holds (the page-48 candidate rule,
		 * radiant_act_controller.h) is refused here (-ENOENT): it
		 * leaves the queue but stays outstanding (act_link_tick()), and
		 * goes again through ctl_send() once the controller lets it. */
		if (ok || !l->ctl_ready || l->head_retired || ended(l, it->counter) ||
		    radiant_act_ctl_retransmit(&l->ctl, now, it->counter, it->data) != 0) {
			pop(l);
		}
		break;
	case ACT_ITEM_ASK:
		/* Not acknowledged: marked again, so the controller names it
		 * once more after its gap, within its limit of asks. */
		if (!ok) {
			for (size_t k = 0; k < RADIANT_ACT_CTL_PROCS; k++) {
				struct radiant_act_ctl_proc *p = &l->ctl.procs[k];

				if (p->used && p->counter == it->counter) {
					p->ask = true;
				}
			}
		}
		pop(l);
		break;
	case ACT_ITEM_FRAME:
	case ACT_ITEM_RAW:      /* its owner retransmits it (the fan sink) */
	default:
		pop(l);
		break;
	}
	pump(l);
}

void act_link_sent(struct act_link *l, int64_t now, bool ok)
{
	ended_transfer(l, now, ok, true);
}

void act_link_unsent(struct act_link *l, int64_t now)
{
	ended_transfer(l, now, false, false);
}

/* Whether a burst of `counter` is already queued (a retransmission or an
 * ask): one more would only repeat it. */
static bool queued(const struct act_link *l, uint32_t counter)
{
	for (uint8_t i = 0; i < l->q_n; i++) {
		const struct act_item *it = &l->q[(l->q_head + i) % ACT_LINK_QUEUE];

		if ((it->kind == ACT_ITEM_COMMAND || it->kind == ACT_ITEM_ASK) &&
		    it->counter == counter) {
			return true;
		}
	}
	return false;
}

/* The commands the controller asks for again (radiant_act_ctl_ask()): the
 * broadcast page 33 showed them ended and their tagged answer never came. */
static void ask_lost(struct act_link *l, int64_t now)
{
	uint32_t counter;
	uint8_t none[24] = { 0 };

	while (l->q_n < ACT_LINK_QUEUE &&
	       radiant_act_ctl_ask(&l->ctl, now, &counter) == 0) {
		if (cmd_of(l, counter) == NULL || queued(l, counter)) {
			continue;
		}
		/* built at the hand-off (pump()), like a command */
		if (enqueue(l, ACT_ITEM_ASK, none, 24u, counter) == 0) {
			l->n.asks++;
		}
	}
}

void act_link_tick(struct act_link *l, int64_t now)
{
	l->now = now;
#if defined(CONFIG_RADIANT_SEC_X25519)
	if (l->pairer_on && !on_old(l)) {
		uint32_t period_ms = (uint32_t)l->p.period * 1000u / 32768u;

		pairer_state(l, radiant_act_pairer_tick(&l->pairer, now));
		if (l->pairer_on && l->ctl_ready && l->first_rc_answered &&
		    radiant_act_pairer_needs_root(&l->pairer, now,
						  period_ms != 0u ? period_ms : 250u)) {
			static const uint8_t rc_body[4] = {
				RADIANT_ACT_OP_REQUEST_CONTROL, 0xFFu, 0xFDu, 0xFFu,
			};
			uint32_t counter;

			radiant_act_pairer_request_sent(&l->pairer, now, l->ctl.session_id,
							l->ctl.counter);
			(void)send_body(l, now, rc_body, sizeof(rc_body), &counter);
		}
		/* Done once joined with the root, or joined without X_AUTH. */
		if (l->pairer.state == RADIANT_ACT_PAIRER_JOINED && l->state == ACT_READY &&
		    (!l->pairer.x_auth || l->pairer.root.have)) {
			l->pairer_on = false;
		}
	}
#endif
	if ((l->state == ACT_JOINING || l->state == ACT_READY || on_old(l)) && l->ctl_ready) {
		join_step(l, now);
	}
	if (l->state == ACT_READY) {
		if (!l->ctl.have_session) {
			for (uint8_t i = 0; i < ACT_LINK_CMDS; i++) {
				if (l->cmds[i].used) {
					ask_session(l, now);
					break;
				}
			}
		}
		send_waiting(l, now);
		ask_lost(l, now);
	}
	for (uint8_t i = 0; i < ACT_LINK_CMDS; i++) {
		struct act_cmd *c = &l->cmds[i];

		if (!c->used) {
			continue;
		}
		if (held(l, c)) {
			/* waiting for the session's confirmation, not for an
			 * answer: kept for ACT_LINK_HOLD_MS */
			if (c->t_held == 0) {
				c->t_held = now;
				l->n.held++;
			}
			if (now - c->t_held < ACT_LINK_HOLD_MS) {
				continue;
			}
		} else {
			c->t_held = 0;
		}
		/* Never taken by the radio, or waiting to go again after the
		 * join, and now older than a burst can say: it can no longer
		 * go out, so it ends now - lost, or unknown if a burst of it
		 * went before. */
		if ((!c->sent || !c->ever_sent) && past_age(now, c->t_enq)) {
			give_up(l, c);
			continue;
		}
		/* Taken by the radio: never answered within
		 * ACT_LINK_ANSWER_MS of its last send (unknown), or accepted
		 * and then silent for ACT_LINK_RUN_MS (page 33 goes at every
		 * change of state, section 7: unknown). */
		if (c->sent) {
			int64_t base = c->t_sent;
			int64_t limit = c->last_state != RADIANT_ACT_STATE_NONE ? ACT_LINK_RUN_MS
										: ACT_LINK_ANSWER_MS;
			int64_t seen;
			bool running;

			/* No tagged answer, but the broadcast page 33 named this
			 * counter: the component took it. In progress there, it
			 * waits as an accepted command does (both tagged answers
			 * of a slow move_to 0 lost ended it unknown mid-move,
			 * bench 2026-12-21 ids 416/508/510); ended there, its
			 * answer is asked for (ask_lost()) within
			 * ACT_LINK_ANSWER_MS of that page. */
			if (c->last_state == RADIANT_ACT_STATE_NONE &&
			    radiant_act_ctl_seen(&l->ctl, c->counter, &seen, &running)) {
				base = seen > base ? seen : base;
				if (running) {
					limit = ACT_LINK_RUN_MS;
				}
			}
			if (now - base >= limit) {
				give_up(l, c);
			}
		}
	}
	pump(l);
}

bool act_link_busy(const struct act_link *l)
{
	if (l->state == ACT_PAIRING || l->state == ACT_JOINING || l->q_n != 0u || l->busy ||
	    (l->state == ACT_READY && l->step != ACT_STEP_DONE)) {
		return true;
	}
#if defined(CONFIG_RADIANT_SEC_X25519)
	if (l->pairer_on) {
		return true;
	}
#endif
	for (uint8_t i = 0; i < ACT_LINK_CMDS; i++) {
		if (l->cmds[i].used) {
			return true;
		}
	}
	return false;
}
