/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_controller.c - the controller side of the Equipment Component
 * Service on RadiANT. See radiant_act_controller.h.
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md);
 * a port of RadiantController (tools/ant_component.py) and RadiantPairer
 * (tools/ant_section28.py).
 */
#include <errno.h>
#include <string.h>

#include <radiant/radiant_act_controller.h>
#include <radiant/radiant_profile_actuator.h>

#include "radiant_act_sec_lock.h"

/* ── Procedures ─────────────────────────────────────────────────────────── */

static struct radiant_act_ctl_proc *find(struct radiant_act_ctl *c,
					 uint32_t counter)
{
	for (size_t i = 0; i < RADIANT_ACT_CTL_PROCS; i++) {
		if (c->procs[i].used && c->procs[i].counter == counter) {
			return &c->procs[i];
		}
	}
	return NULL;
}

/* A free entry; else the oldest that is settled (retired, or answered with
 * a terminal state); else the oldest. */
static struct radiant_act_ctl_proc *alloc(struct radiant_act_ctl *c)
{
	struct radiant_act_ctl_proc *settled = NULL;
	struct radiant_act_ctl_proc *oldest = NULL;

	for (size_t i = 0; i < RADIANT_ACT_CTL_PROCS; i++) {
		struct radiant_act_ctl_proc *p = &c->procs[i];

		if (!p->used) {
			memset(p, 0, sizeof(*p));
			p->used = true;
			p->serial = c->serial++;
			return p;
		}
		if ((!p->outstanding || (p->has_result &&
		     radiant_act_state_terminal(p->state))) &&
		    (settled == NULL || p->serial < settled->serial)) {
			settled = p;
		}
		if (oldest == NULL || p->serial < oldest->serial) {
			oldest = p;
		}
	}
	if (settled == NULL) {
		settled = oldest;
	}
	memset(settled, 0, sizeof(*settled));
	settled->used = true;
	settled->serial = c->serial++;
	return settled;
}

/* The next counter, its block persisted before first use (section 6). */
static int next_counter(struct radiant_act_ctl *c, uint32_t *out)
{
	if (c->counter == 0) {
		return -ERANGE;          /* 2^32 used: pair again */
	}
	if (c->counter >= c->reserved_end) {
		uint32_t end = c->counter + RADIANT_ACT_CTL_BLOCK;

		if (end < c->counter) {
			end = 0xFFFFFFFFu;
		}
		if (c->io.persist != NULL &&
		    c->io.persist(c->io.user, end) != 0) {
			return -EIO;
		}
		c->reserved_end = end;
	}
	*out = c->counter++;
	return 0;
}

static struct radiant_act_peer peer_of(const struct radiant_act_ctl *c)
{
	struct radiant_act_peer peer = {
		.device_type = c->device_type,
		.devnum = c->devnum,
		.session_id = c->session_id,
		.slot = c->slot,
	};
	return peer;
}

static int burst(struct radiant_act_ctl *c, uint32_t counter, uint8_t code,
		 uint8_t age, const uint8_t *body, size_t len, uint8_t out[24])
{
	struct radiant_act_cmd_head h = {
		.slot = c->slot,
		.max_age_code = code,
		.session_check = (uint8_t)(c->session_id & 0xFFu),
		.counter = counter,
		.age = age,
	};
	struct radiant_act_peer peer = peer_of(c);
	int err = radiant_act_cmd_encode(&h, body, len, out);

	if (err != 0) {
		return err;
	}
	return radiant_act_burst_seal(&c->k_sess, &peer, out);
}

void radiant_act_ctl_destroy(struct radiant_act_ctl *c)
{
	if (c == NULL) {
		return;
	}
	radiant_sec_key_destroy(&c->k_sess);
	radiant_sec_wipe(c, sizeof(*c));
}

void radiant_act_ctl_init(struct radiant_act_ctl *c, const uint8_t k_slot[16],
			  uint8_t slot, uint8_t device_type, uint16_t devnum,
			  uint32_t restored_end,
			  const struct radiant_act_ctl_io *io)
{
	memset(c, 0, sizeof(*c));
	memcpy(c->k_slot, k_slot, 16);
	c->slot = slot;
	c->device_type = device_type;
	c->devnum = devnum;
	/* after a restart, begin at the reserved end: nothing below it is
	 * known unused */
	c->counter = restored_end != 0 ? restored_end : 1u;
	c->reserved_end = c->counter;
	if (io != NULL) {
		c->io = *io;
	}
}

int radiant_act_ctl_set_session(struct radiant_act_ctl *c,
				uint32_t session_id)
{
	int err = radiant_act_k_sess(c->k_slot, session_id, c->devnum,
				     &c->k_sess);

	if (err != 0) {
		c->have_session = false;
		c->confirmed = false;
		return err;
	}
	if (!c->have_session || c->session_id != session_id) {
		c->confirmed = false; /* a candidate until a tagged answer */
	}
	c->session_id = session_id;
	c->have_session = true;
	return 0;
}

int radiant_act_ctl_command(struct radiant_act_ctl *c, int64_t now_ms,
			    const uint8_t *body, size_t len,
			    uint8_t max_age_code, uint8_t out[24],
			    uint32_t *counter)
{
	struct radiant_act_ctl_proc *p;
	uint32_t n;
	int err;

	if (!c->have_session) {
		return -EAGAIN;
	}
	if (body == NULL || len == 0 || len > 8 || max_age_code > 15) {
		return -EINVAL;
	}
	err = next_counter(c, &n);
	if (err != 0) {
		return err;
	}
	err = burst(c, n, max_age_code, 0, body, len, out);
	if (err != 0) {
		return err;
	}
	p = alloc(c);
	p->counter = n;
	p->session_id = c->session_id;
	p->outstanding = true;
	p->t0_ms = now_ms;
	p->max_age_code = max_age_code;
	p->body_len = (uint8_t)len;
	memcpy(p->body, body, len);
	if (counter != NULL) {
		*counter = n;
	}
	return 0;
}

static uint32_t age_of(int64_t now_ms, int64_t t0_ms)
{
	int64_t d = now_ms - t0_ms;

	if (d <= 0) {
		return 0;
	}
	return d > 0x7FFFFFFF ? 0x7FFFFFFFu : (uint32_t)d;
}

int radiant_act_ctl_retransmit(struct radiant_act_ctl *c, int64_t now_ms,
			       uint32_t counter, uint8_t out[24])
{
	struct radiant_act_ctl_proc *p = find(c, counter);
	uint8_t age;

	if (p == NULL || !p->outstanding || p->is_ri || p->held ||
	    !c->have_session) {
		return -ENOENT;  /* a held command waits for the confirmation */
	}
	age = radiant_act_age_so_far_byte(age_of(now_ms, p->t0_ms));
	if (age >= RADIANT_ACT_MAX_AGE_SO_FAR) {
		return -ETIMEDOUT;
	}
	return burst(c, counter, p->max_age_code, age, p->body, p->body_len,
		     out);
}

int radiant_act_ctl_ri(struct radiant_act_ctl *c, int64_t now_ms,
		       uint8_t control, uint8_t action, uint8_t press_id,
		       uint32_t age_ms, uint8_t out[8], uint32_t *counter)
{
	struct radiant_act_peer peer;
	struct radiant_act_ctl_proc *p;
	struct radiant_act_p35 f;
	uint32_t n;
	int err;

	if (!c->have_session) {
		return -EAGAIN;
	}
	err = next_counter(c, &n);
	if (err != 0) {
		return err;
	}
	f.control = control & 0x0Fu;
	f.action = action & 3u;
	f.press_lo = press_id & 3u;
	f.counter_lo = (uint16_t)(n & 0xFFFu);
	f.age_code = radiant_act_ri_age_code(age_ms);
	radiant_act_p35_head(&f, out);
	peer = peer_of(c);
	err = radiant_act_ri_seal(&c->k_sess, &peer, n, out);
	if (err != 0) {
		return err;
	}
	p = alloc(c);
	p->counter = n;
	p->session_id = c->session_id;
	p->outstanding = true;
	p->is_ri = true;
	p->t0_ms = now_ms;
	if (counter != NULL) {
		*counter = n;
	}
	return 0;
}

/* Section 6 and 14.1: a command answered *rejected: stale session* goes
 * again under the new id with its original age and maximum age; one past
 * its maximum, or past 2.52 s, expires. The refusal is what makes this
 * safe (owner ruling 23, 2026-12-19): the component refused it under
 * another id, so it did not run. */
static void resend(struct radiant_act_ctl *c, int64_t now_ms,
		   struct radiant_act_ctl_proc *old)
{
	uint32_t age_ms = age_of(now_ms, old->t0_ms);
	uint8_t code = old->max_age_code;
	struct radiant_act_ctl_proc copy = *old;
	struct radiant_act_ctl_proc *p;
	uint8_t out[24];
	uint32_t n;

	if ((code != 0 && age_ms > radiant_act_max_age_ms(code, 0)) ||
	    radiant_act_age_so_far_byte(age_ms) >= RADIANT_ACT_MAX_AGE_SO_FAR) {
		old->has_result = true;
		old->state = RADIANT_ACT_EXPIRED;
		old->reason = RADIANT_ACT_R_NONE;
		return;
	}
	if (next_counter(c, &n) != 0 ||
	    burst(c, n, code, radiant_act_age_so_far_byte(age_ms), copy.body,
		  copy.body_len, out) != 0) {
		old->has_result = true;
		old->state = RADIANT_ACT_FAILED;
		old->reason = RADIANT_ACT_R_NONE;
		return;
	}
	p = alloc(c);
	p->counter = n;
	p->session_id = c->session_id;
	p->outstanding = true;
	p->t0_ms = copy.t0_ms;
	p->max_age_code = code;
	p->body_len = copy.body_len;
	memcpy(p->body, copy.body, copy.body_len);
	if (c->io.send != NULL) {
		c->io.send(c->io.user, out, n);
	}
}

/* The held commands, once the session is confirmed: in the order they were
 * sent (by serial), each resent under the confirmed id (refused under
 * another id, so it never ran); or, if that id is the one it was sent under
 * (a forged page 48, a forged refusal, or a lost answer across a bounce),
 * asked again under its own counter through io.send (its retransmissions
 * were withheld while it was held), which is idempotent: the component
 * answers a counter it has seen with its result. That one is never resent
 * under a new counter (owner ruling 23, 2026-12-19): the refusal that held
 * it was not the component's, so it may have run with its answer lost. If
 * it never reached the component, which has since taken a higher counter,
 * it is dropped there and ends unanswered at the caller: a lost command
 * over one run twice. */
static void release_one(struct radiant_act_ctl *c, int64_t now_ms,
			struct radiant_act_ctl_proc *p)
{
	uint8_t out[24];

	p->held = false;
	p->stale = false;
	if (p->session_id == c->session_id) {
		/* never stale: it stays outstanding, asked again */
		if (c->io.send != NULL &&
		    radiant_act_ctl_retransmit(c, now_ms, p->counter, out) == 0) {
			c->resend_from = p->counter;
			c->io.send(c->io.user, out, p->counter);
			c->resend_from = 0;
		}
		return;
	}
	p->outstanding = false;
	if (c->have_session) {
		c->resend_from = p->counter;
		resend(c, now_ms, p);
		c->resend_from = 0;
	}
}

static void release_held(struct radiant_act_ctl *c, int64_t now_ms)
{
	uint32_t held[RADIANT_ACT_CTL_PROCS];
	size_t n_held = 0;

	for (size_t i = 0; i < RADIANT_ACT_CTL_PROCS; i++) {
		if (c->procs[i].used && c->procs[i].held) {
			size_t j = n_held++;

			while (j > 0 && find(c, held[j - 1])->serial >
					c->procs[i].serial) {
				held[j] = held[j - 1];
				j--;
			}
			held[j] = c->procs[i].counter;
		}
	}
	for (size_t i = 0; i < n_held; i++) {
		struct radiant_act_ctl_proc *p = find(c, held[i]);

		if (p != NULL && p->held) {
			release_one(c, now_ms, p);
		}
	}
}

static void hear_session(struct radiant_act_ctl *c, int64_t now_ms,
			 uint32_t sid)
{
	if (c->have_session && sid != c->session_id) {
		/* section 9: what was outstanding in the old session failed; a
		 * command refused stale (held or not) is the resend's below. A
		 * press never answered fails too: it may have run before the
		 * restart, so it is not sent again (owner ruling 23) */
		for (size_t i = 0; i < RADIANT_ACT_CTL_PROCS; i++) {
			struct radiant_act_ctl_proc *p = &c->procs[i];

			if (!p->used || !p->outstanding || p->stale) {
				continue;
			}
			if (!p->has_result ||
			    !radiant_act_state_terminal(p->state)) {
				p->has_result = true;
				p->state = RADIANT_ACT_FAILED;
				p->reason = RADIANT_ACT_R_RESTART;
			}
			p->outstanding = false;
		}
	}
	if (!c->have_session || sid != c->session_id) {
		(void)radiant_act_ctl_set_session(c, sid);
	}
	for (size_t i = 0; i < RADIANT_ACT_CTL_PROCS; i++) {
		struct radiant_act_ctl_proc *p = &c->procs[i];

		if (!p->used || !p->stale || p->held) {
			continue;
		}
		if (p->session_id == sid) {
			/* the id has not changed: the refusal was not about
			 * this command (or was forged); it stays outstanding */
			p->stale = false;
			continue;
		}
		/* page 48 is untagged: the resend waits for a tagged answer
		 * under the new id (owner ruling 2026-12-19). Request Control
		 * alone goes at once: it runs twice harmlessly, the new session
		 * refuses everything else until it, and its tagged answer is
		 * the confirmation. */
		p->held = true;
		if (p->body_len > 0 &&
		    p->body[0] == RADIANT_ACT_OP_REQUEST_CONTROL) {
			release_one(c, now_ms, p);
		}
	}
	if (c->confirmed) {
		release_held(c, now_ms);
	}
}

/* A verified tagged answer under the current id: the candidate is the
 * component's session, and what was held goes. */
static void confirm(struct radiant_act_ctl *c, int64_t now_ms)
{
	if (!c->confirmed) {
		c->confirmed = true;
		release_held(c, now_ms);
	}
}

int radiant_act_ctl_hear(struct radiant_act_ctl *c, int64_t now_ms,
			 const uint8_t *data, size_t len, uint32_t *counter)
{
	struct radiant_act_p33 f;
	struct radiant_act_peer peer;
	uint32_t got;

	if (data == NULL || (len != 8 && len != 16)) {
		return -EINVAL;
	}
	if (data[0] == RADIANT_ACT_PAGE_DISCOVERY) {
		struct radiant_act_p48 p48;

		if (radiant_act_p48_decode(data, &p48) == 0) {
			hear_session(c, now_ms, p48.session_id);
		}
		return 0;
	}
	if (data[0] != RADIANT_ACT_PAGE_STATUS ||
	    radiant_act_p33_decode(data, &f) != 0) {
		return 0;
	}
	if (len == 8) {
		if (f.state == RADIANT_ACT_REJECTED &&
		    f.reason == RADIANT_ACT_R_STALE_SESSION &&
		    f.slot == c->slot) {
			for (size_t i = 0; i < RADIANT_ACT_CTL_PROCS; i++) {
				struct radiant_act_ctl_proc *p = &c->procs[i];

				/* untagged: a hint only. A command the
				 * component answered (tagged) took its
				 * counter, so the refusal is not about it;
				 * nor about a page 35 frame, which has no
				 * session byte to refuse (14.4) */
				if (p->used && p->outstanding &&
				    !p->has_result && !p->is_ri &&
				    (p->counter & 0xFFFFu) == f.procedure) {
					p->stale = true;
				}
			}
		} else if (f.slot == c->slot && (radiant_act_state_terminal(f.state) ||
						 f.state < RADIANT_ACT_COMPLETED)) {
			bool ended = radiant_act_state_terminal(f.state);

			for (size_t i = 0; i < RADIANT_ACT_CTL_PROCS; i++) {
				struct radiant_act_ctl_proc *p = &c->procs[i];

				/* untagged: timing and when to ask, never a
				 * result. Only the page naming this command's
				 * own procedure counts: another counter's end
				 * (the command before it) says nothing of it */
				if (!p->used || !p->outstanding || p->is_ri || p->held ||
				    p->stale || (p->counter & 0xFFFFu) != f.procedure) {
					continue;
				}
				p->seen = true;
				p->seen_ms = now_ms;
				p->running = !ended;
				/* Its own tagged answer may be lost for good: the
				 * component sends it once (radiant_act_ctl_ask()) */
				if (ended &&
				    !(p->has_result && radiant_act_state_terminal(p->state))) {
					p->ask = true;
				}
			}
		}
		return 0;
	}
	if (!c->have_session) {
		return 0;
	}
	peer = peer_of(c);
	for (size_t i = 0; i < RADIANT_ACT_CTL_PROCS; i++) {
		struct radiant_act_ctl_proc *p = &c->procs[i];

		if (!p->used || (!p->outstanding && !p->has_result) ||
		    (p->counter & 0xFFFFu) != f.procedure) {
			continue;
		}
		if (!radiant_act_tagged_page_verify(&c->k_sess, &peer,
						    p->counter, data)) {
			continue;
		}
		/* tagged under this session's key: the component holds K_slot,
		 * so the session is the component's own, and this command was
		 * heard under its counter (a refusal naming it was not about it) */
		p->stale = false;
		p->held = false;
		if (p->has_result && radiant_act_state_terminal(p->state) &&
		    !radiant_act_state_terminal(f.state)) {
			confirm(c, now_ms);
			return 0;        /* a late progress after the end */
		}
		p->has_result = true;
		p->state = f.state;
		p->reason = f.reason;
		got = p->counter;
		confirm(c, now_ms);
		if (counter != NULL) {
			*counter = got;
		}
		return 1;
	}
	return 0;
}

/* Asked for again only while it is still the component's to answer: sent in
 * the current session, not held or stale, no terminal tagged answer. */
static bool askable(const struct radiant_act_ctl *c,
		    const struct radiant_act_ctl_proc *p)
{
	return p->used && p->outstanding && !p->is_ri && !p->held && !p->stale &&
	       c->have_session && p->session_id == c->session_id &&
	       !(p->has_result && radiant_act_state_terminal(p->state));
}

int radiant_act_ctl_ask(struct radiant_act_ctl *c, int64_t now_ms,
			uint32_t *counter)
{
	struct radiant_act_ctl_proc *best = NULL;

	for (size_t i = 0; i < RADIANT_ACT_CTL_PROCS; i++) {
		struct radiant_act_ctl_proc *p = &c->procs[i];

		if (!p->ask) {
			continue;
		}
		if (!askable(c, p) || p->asks >= RADIANT_ACT_CTL_ASKS) {
			p->ask = false;
			continue;
		}
		if (p->asks != 0u && now_ms - p->ask_ms < RADIANT_ACT_CTL_ASK_GAP_MS) {
			continue;
		}
		if (best == NULL || p->serial < best->serial) {
			best = p;
		}
	}
	if (best == NULL) {
		return -ENOENT;
	}
	best->ask = false;
	best->asks++;
	best->ask_ms = now_ms;
	if (counter != NULL) {
		*counter = best->counter;
	}
	return 0;
}

int radiant_act_ctl_ask_burst(struct radiant_act_ctl *c, int64_t now_ms,
			      uint32_t counter, uint8_t out[24])
{
	struct radiant_act_ctl_proc *p = find(c, counter);
	uint8_t age;

	if (p == NULL || !askable(c, p)) {
		return -ENOENT;
	}
	/* saturates at 2.52 s, where retransmit() stops */
	age = radiant_act_age_so_far_byte(age_of(now_ms, p->t0_ms));
	return burst(c, counter, p->max_age_code, age, p->body, p->body_len, out);
}

bool radiant_act_ctl_tagged(const struct radiant_act_ctl *c, uint32_t counter,
			    const uint8_t data[16])
{
	struct radiant_act_peer peer;

	if (!c->have_session) {
		return false;
	}
	peer = peer_of(c);
	return radiant_act_tagged_page_verify(&c->k_sess, &peer, counter, data);
}

bool radiant_act_ctl_seen(const struct radiant_act_ctl *c, uint32_t counter,
			  int64_t *seen_ms, bool *running)
{
	for (size_t i = 0; i < RADIANT_ACT_CTL_PROCS; i++) {
		const struct radiant_act_ctl_proc *p = &c->procs[i];

		if (p->used && p->counter == counter && p->outstanding && p->seen) {
			if (seen_ms != NULL) {
				*seen_ms = p->seen_ms;
			}
			if (running != NULL) {
				*running = p->running;
			}
			return true;
		}
	}
	return false;
}

bool radiant_act_ctl_result(const struct radiant_act_ctl *c, uint32_t counter,
			    uint8_t *state, uint8_t *reason)
{
	for (size_t i = 0; i < RADIANT_ACT_CTL_PROCS; i++) {
		const struct radiant_act_ctl_proc *p = &c->procs[i];

		if (p->used && p->counter == counter && p->has_result) {
			if (state != NULL) {
				*state = p->state;
			}
			if (reason != NULL) {
				*reason = p->reason;
			}
			return true;
		}
	}
	return false;
}

/* ── The pairing window (28.1) and the root set (28.2.4) ────────────────── */

#if defined(CONFIG_RADIANT_SEC_X25519)

static void pair_fail(struct radiant_act_pairer *p,
		      enum radiant_act_pair_state why)
{
	p->state = why;
	radiant_sec_wipe(p->scalar, sizeof(p->scalar)); /* the window is over */
	radiant_sec_wipe(p->k_slot, sizeof(p->k_slot)); /* never confirmed */
}

int radiant_act_pairer_init(struct radiant_act_pairer *p, int64_t now_ms,
			    uint8_t window, uint8_t kind,
			    const uint8_t scalar[32],
			    const struct radiant_act_root *restored,
			    const struct radiant_act_pairer_io *io)
{
	uint8_t pub[32];
	int err;

	memset(p, 0, sizeof(*p));
	memcpy(p->scalar, scalar, 32);
	err = radiant_act_public_key(scalar, pub);
	if (err == 0) {
		err = radiant_act_key_set(pub, p->my_set);
	}
	memset(pub, 0, sizeof(pub));
	if (err != 0) {
		return err;
	}
	p->state = RADIANT_ACT_PAIRER_SEARCHING;
	p->window = window;
	p->kind = kind;
	p->started_ms = now_ms;
	p->slot = 0xFF;
	if (restored != NULL && restored->have) {
		p->root = *restored;
	}
	if (io != NULL) {
		p->io = *io;
	}
	return 0;
}

static bool excluded(const struct radiant_act_pairer *p, uint16_t devnum)
{
	for (uint8_t i = 0; i < p->n_exclude; i++) {
		if (p->exclude[i] == devnum) {
			return true;
		}
	}
	return false;
}

bool radiant_act_pairer_candidate(struct radiant_act_pairer *p,
				  int64_t now_ms, uint16_t devnum)
{
	if (p->state != RADIANT_ACT_PAIRER_SEARCHING || excluded(p, devnum)) {
		return false;
	}
	p->devnum = devnum;
	p->have_devnum = true;
	p->since_ms = now_ms;
	p->candidate_ms = now_ms;
	p->key_have = 0;                /* another master's are not this one's */
	p->state = RADIANT_ACT_PAIRER_MATCHING;
	return true;
}

/* The candidate is not the one: the search goes on without it (28.1.2). */
static void leave_candidate(struct radiant_act_pairer *p)
{
	if (p->n_exclude < RADIANT_ACT_PAIRER_EXCLUDE) {
		p->exclude[p->n_exclude++] = p->devnum;
	} else {
		memmove(&p->exclude[0], &p->exclude[1],
			sizeof(p->exclude) - sizeof(p->exclude[0]));
		p->exclude[RADIANT_ACT_PAIRER_EXCLUDE - 1] = p->devnum;
	}
	p->have_devnum = false;
	p->state = RADIANT_ACT_PAIRER_SEARCHING;
}

static void root_unwrap(struct radiant_act_pairer *p)
{
	struct radiant_act_root got = { .have = true };
	uint8_t set[30];
	int err;

	memcpy(set, p->root_chunks, sizeof(set));
	p->root_have = 0;
	if (!p->asked) {
		return;
	}
	err = radiant_act_root_unwrap(p->k_slot, p->devnum, set, &p->ask,
				      got.k_bcast, &got.generation, &got.w);
	if (err != 0) {
		return;                       /* not ours, or not this answer */
	}
	if (p->root.have && got.generation < p->root.generation) {
		memset(&got, 0, sizeof(got));
		return;                       /* never below the highest G */
	}
	p->root = got;
	p->asks = 0;
	if (p->mismatch && p->asked_ms >= p->mismatch_ms) {
		p->mismatch = false;
	}
	if (p->io.persist_root != NULL) {
		p->io.persist_root(p->io.user, &p->root);
	}
	memset(&got, 0, sizeof(got));
}

/* Frame 0 gives the window's time left in whole seconds, and is repeated for a step. */
#define KEY_SLACK_MS 500

/* With all six key frames, on the window wanted (a frame 0 said so): the exchange. */
static void exchange(struct radiant_act_pairer *p)
{
	if (p->key_have != 0x3Fu) {
		return;
	}
	if (!radiant_act_key_set_ok(p->key_chunks)) {
		p->key_have = 0;          /* start the set again */
		return;
	}
	if (radiant_act_k_slot_exchange(p->scalar, NULL, p->key_chunks,
					p->k_slot) != 0) {
		pair_fail(p, RADIANT_ACT_PAIRER_FAILED); /* refused key */
		return;
	}
	/* one exchange per window: the private key is spent (its
	 * public set, sent on every try, stays in my_set) */
	radiant_sec_wipe(p->scalar, sizeof(p->scalar));
	p->state = RADIANT_ACT_PAIRER_SENDING;
	p->reply_index = 0;
	p->tries = 0;
}

static void key_frame(struct radiant_act_pairer *p, int64_t now_ms,
		      const struct radiant_act_pair_decoded *fr)
{
	if (fr->index < 1 || fr->index > RADIANT_ACT_PAIR_KEY_FRAMES) {
		return;
	}
	if (p->key_have == 0u) {
		p->key_ms = now_ms;
	}
	memcpy(&p->key_chunks[6u * (fr->index - 1u)], fr->chunk, 6);
	p->key_have |= (uint8_t)(1u << (fr->index - 1u));
}

enum radiant_act_pair_state radiant_act_pairer_hear(
	struct radiant_act_pairer *p, int64_t now_ms, uint16_t devnum,
	const uint8_t page[8])
{
	struct radiant_act_pair_decoded fr;

	if (!p->have_devnum || devnum != p->devnum) {
		return p->state;
	}
	if (page[0] == RADIANT_ACT_PAGE_DISCOVERY_2 && page[1] == 3) {
		struct radiant_act_p49 f;

		if (radiant_act_p49_decode(page, &f) == 0 && p->root.have &&
		    f.anchor.generation != (p->root.generation & 0xFFu)) {
			p->mismatch = true;
			p->mismatch_ms = now_ms;
		}
		return p->state;
	}
	if (page[0] != RADIANT_ACT_PAGE_PAIRING) {
		return p->state;
	}
	radiant_act_pair_decode(page, &fr);
	switch (p->state) {
	case RADIANT_ACT_PAIRER_MATCHING:
		if (fr.frame == RADIANT_ACT_PF_KEY) {
			/* it has a window: its frame 0 is worth waiting for, and
			 * the key frames before it need not come round again */
			p->since_ms = now_ms;
			key_frame(p, now_ms, &fr);
			break;
		}
		if (fr.frame != RADIANT_ACT_PF_BEACON) {
			break;          /* a result or a root: a window's end */
		}
		if (fr.beacon.window != p->window ||
		    (p->kind != 0 && fr.beacon.kind != p->kind)) {
			leave_candidate(p); /* not the window wanted */
			break;
		}
		if (fr.beacon.room == 0) {
			pair_fail(p, RADIANT_ACT_PAIRER_TABLE_FULL);
			break;
		}
		p->x_auth = fr.beacon.x_auth;
		p->state = RADIANT_ACT_PAIRER_KEYS;
		p->since_ms = now_ms;
		if (now_ms - p->key_ms > RADIANT_ACT_PAIRER_WINDOW_MS + KEY_SLACK_MS -
						 1000 * (int64_t)fr.beacon.remaining_s) {
			p->key_have = 0; /* from before this window opened, which
					  * has a key of its own */
		}
		exchange(p);
		break;
	case RADIANT_ACT_PAIRER_KEYS:
		if (fr.frame == RADIANT_ACT_PF_KEY) {
			key_frame(p, now_ms, &fr);
			exchange(p);
		}
		break;
	case RADIANT_ACT_PAIRER_RESULT: {
		uint32_t id;

		if (fr.frame != RADIANT_ACT_PF_RESULT) {
			break;
		}
		if (fr.status == RADIANT_ACT_PAIR_TABLE_FULL) {
			pair_fail(p, RADIANT_ACT_PAIRER_TABLE_FULL);
		} else if (fr.status != RADIANT_ACT_PAIR_ACCEPTED ||
			   radiant_act_key_id(p->k_slot, &id) != 0 ||
			   fr.key_id != id) {
			pair_fail(p, RADIANT_ACT_PAIRER_FAILED);
		} else {
			p->slot = fr.slot;
			p->state = RADIANT_ACT_PAIRER_CONFIRMING;
			p->since_ms = now_ms;
		}
		break;
	}
	case RADIANT_ACT_PAIRER_JOINED:
		if (fr.frame != RADIANT_ACT_PF_ROOT ||
		    fr.index >= RADIANT_ACT_PAIR_ROOT_FRAMES) {
			break;
		}
		memcpy(&p->root_chunks[6u * fr.index], fr.chunk, 6);
		p->root_have |= (uint8_t)(1u << fr.index);
		if (p->root_have == 0x1Fu) {
			root_unwrap(p);
		}
		break;
	default:
		break;
	}
	return p->state;
}

bool radiant_act_pairer_next_reply(const struct radiant_act_pairer *p,
				   uint8_t out[8])
{
	if (p->state != RADIANT_ACT_PAIRER_SENDING) {
		return false;
	}
	return radiant_act_key_frame_encode(RADIANT_ACT_PAGE_PAIRING_REPLY,
					    p->reply_index, p->my_set,
					    out) == 0;
}

void radiant_act_pairer_acked(struct radiant_act_pairer *p, int64_t now_ms,
			      bool ok)
{
	if (p->state != RADIANT_ACT_PAIRER_SENDING) {
		return;
	}
	if (ok) {
		p->reply_index++;
		p->tries = 0;
		if (p->reply_index == RADIANT_ACT_PAIR_KEY_FRAMES) {
			p->state = RADIANT_ACT_PAIRER_RESULT;
			p->since_ms = now_ms;
		}
	} else if (++p->tries >= RADIANT_ACT_PAIRER_FRAME_RETRIES) {
		pair_fail(p, RADIANT_ACT_PAIRER_FAILED);
	}
}

void radiant_act_pairer_request_sent(struct radiant_act_pairer *p,
				     int64_t now_ms, uint32_t session_id,
				     uint32_t counter)
{
	p->asked = true;
	p->ask.session_id = session_id;
	p->ask.counter = counter;
	p->ask.slot = p->slot;
	p->asked_ms = now_ms;
}

void radiant_act_pairer_answered(struct radiant_act_pairer *p, bool ok)
{
	/* a verified answer confirms the slot whatever its result (28.1.6) */
	(void)ok;
	if (p->state == RADIANT_ACT_PAIRER_CONFIRMING) {
		p->state = RADIANT_ACT_PAIRER_JOINED;
	}
}

bool radiant_act_pairer_needs_root(struct radiant_act_pairer *p,
				   int64_t now_ms, uint32_t period_ms)
{
	if (p->state != RADIANT_ACT_PAIRER_JOINED || !p->x_auth || !p->asked) {
		return false;
	}
	if (p->mismatch) {
		if (!p->have_mismatch_ask ||
		    now_ms - p->last_mismatch_ask_ms >=
		    (int64_t)RADIANT_ACT_MISMATCH_ASK_PERIODS * period_ms) {
			p->have_mismatch_ask = true;
			p->last_mismatch_ask_ms = now_ms;
			return true;
		}
		return false;
	}
	if (!p->root.have && p->asks < RADIANT_ACT_ROOT_ASKS &&
	    now_ms - p->asked_ms >=
	    (int64_t)RADIANT_ACT_ROOT_MISS_MESSAGES * period_ms) {
		p->asks++;
		return true;
	}
	return false;
}

enum radiant_act_pair_state radiant_act_pairer_tick(
	struct radiant_act_pairer *p, int64_t now_ms)
{
	switch (p->state) {
	case RADIANT_ACT_PAIRER_JOINED:
	case RADIANT_ACT_PAIRER_FAILED:
	case RADIANT_ACT_PAIRER_TABLE_FULL:
		return p->state;
	default:
		break;
	}
	if (p->state == RADIANT_ACT_PAIRER_MATCHING &&
	    (now_ms - p->since_ms >= RADIANT_ACT_PAIRER_CANDIDATE_WAIT_MS ||
	     now_ms - p->candidate_ms >= RADIANT_ACT_PAIRER_CANDIDATE_MAX_MS)) {
		leave_candidate(p);
	}
	if (p->state == RADIANT_ACT_PAIRER_KEYS &&
	    now_ms - p->since_ms >= RADIANT_ACT_PAIRER_KEYS_WAIT_MS) {
		pair_fail(p, RADIANT_ACT_PAIRER_FAILED);
	}
	if (p->state == RADIANT_ACT_PAIRER_RESULT &&
	    now_ms - p->since_ms >= RADIANT_ACT_PAIRER_RESULT_WAIT_MS) {
		pair_fail(p, RADIANT_ACT_PAIRER_FAILED);
	}
	if (p->state == RADIANT_ACT_PAIRER_CONFIRMING &&
	    now_ms - p->since_ms >= RADIANT_ACT_PAIRER_ANSWER_WAIT_MS) {
		pair_fail(p, RADIANT_ACT_PAIRER_FAILED);
	}
	if ((p->state == RADIANT_ACT_PAIRER_SEARCHING ||
	     p->state == RADIANT_ACT_PAIRER_MATCHING) &&
	    now_ms - p->started_ms >= RADIANT_ACT_PAIRER_READY_MS) {
		pair_fail(p, RADIANT_ACT_PAIRER_FAILED);
	}
	return p->state;
}

#endif /* CONFIG_RADIANT_SEC_X25519 */
