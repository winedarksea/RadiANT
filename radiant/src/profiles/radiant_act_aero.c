/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_aero.c - the active aero element (docs/radiant-future-
 * components.md section 4) on radiant_act_core. See radiant_act_aero.h.
 *
 * Provenance: this project's own specification; the reference model is
 * tools/ant_component.py class Aero, followed rule for rule (its float
 * position included, so the parity transcripts of tools/ec_kind_parity.py
 * aero match byte for byte). No ANT+ document was read for it.
 */
#include <errno.h>
#include <string.h>

#include <radiant/radiant_act_aero.h>

#define ST(x)  RADIANT_ACT_##x
/* page 1's 2-bit position basis: not known (24.2) */
#define POS_BASIS_UNKNOWN 3u
#define R(x)   RADIANT_ACT_R_##x
#define OP(x)  RADIANT_ACT_OP_##x
#define CLS(x) RADIANT_ACT_CLS_##x
#define LOCK(x) RADIANT_ACT_AERO_LOCK_##x

static struct radiant_act_aero *aero_of(struct radiant_act_core *c)
{
	return c->kind_state;
}

/* ── Numbers without libm ───────────────────────────────────────────────── */

static double fabs_(double x)
{
	return x < 0.0 ? -x : x;
}

/* Python's round() of a position (0-100): half to even. */
static uint8_t round_pos(double x)
{
	int64_t t;
	double d;

	if (x <= 0.0) {
		return 0;
	}
	t = (int64_t)x;
	d = x - (double)t;
	if (d > 0.5 || (d == 0.5 && (t & 1))) {
		t++;
	}
	return t > 255 ? 255u : (uint8_t)t;
}

/* _remaining_s: whole seconds, rounded up, at most 0xFC. */
static uint8_t remaining_s(double ms)
{
	int64_t t = (int64_t)ms;
	int64_t s;

	if (ms <= 0.0) {
		return 0;
	}
	s = (double)t == ms ? (t + 999) / 1000 : t / 1000 + 1;
	return s > 0xFC ? 0xFCu : (uint8_t)s;
}

static int64_t param_or(const struct radiant_act_core *c, uint8_t pid,
			int64_t dflt)
{
	int64_t v;

	/* the model's `params.get(pid) or dflt`: a zero takes the default */
	if (!radiant_act_param(c, pid, &v) || v == 0) {
		return dflt;
	}
	return v;
}

static void nvm_lock(struct radiant_act_core *c)
{
	if (c->io.nvm_write != NULL) {
		(void)c->io.nvm_write(c->io.user, RADIANT_ACT_NVM_LOCK, 0);
	}
}

/* ── Configuration ──────────────────────────────────────────────────────── */

void radiant_act_aero_config_defaults(struct radiant_act_aero_config *ac)
{
	memset(ac, 0, sizeof(*ac));
	ac->element_type = RADIANT_ACT_AERO_TYPE_OTHER;
	ac->feedback = RADIANT_ACT_AERO_FEEDBACK_ESTIMATED;
	ac->power_loss = RADIANT_ACT_AERO_PL_HOLDS;
	ac->power_loss_moves_to = 0xFF;
	ac->resolution = 5;
	ac->home_lowest = true;
	ac->rises = RADIANT_ACT_AERO_FX_DRAG | RADIANT_ACT_AERO_FX_COOLING;
	ac->home_to_full_ms = 1000;
	ac->full_to_home_ms = 1000;
}

void radiant_act_aero_init(struct radiant_act_aero *a,
			   const struct radiant_act_aero_config *ac)
{
	memset(a, 0, sizeof(*a));
	a->cfg = *ac;
	if (a->cfg.npositions > RADIANT_ACT_AERO_POSITIONS_MAX) {
		a->cfg.npositions = RADIANT_ACT_AERO_POSITIONS_MAX;
	}
	if (a->cfg.home_to_full_ms == 0u) {
		a->cfg.home_to_full_ms = 1;
	}
	if (a->cfg.full_to_home_ms == 0u) {
		a->cfg.full_to_home_ms = 1;
	}
	/* the model's rates in %/ms (Aero.rate, Aero.rate_home) */
	a->rate_up = 100.0 / (double)a->cfg.home_to_full_ms;
	a->rate_home = 100.0 / (double)a->cfg.full_to_home_ms;
	a->position = (double)a->cfg.fallback_position;
	a->lock = LOCK(UNLOCKED);
	a->lock_proc = RADIANT_ACT_NO_PROC;
	/* 4.4: an estimated position is unknown from the first boot too,
	 * until the element's reference run (follow-up accepted 2026-12-19) */
	a->no_reference = a->cfg.feedback != RADIANT_ACT_AERO_FEEDBACK_MEASURED;
}

void radiant_act_aero_configure(const struct radiant_act_aero_config *ac,
				struct radiant_act_config *cfg)
{
	cfg->kind = RADIANT_ACT_KIND_AERO;
	cfg->modes = (1u << ST(MODE_MANUAL)) | (1u << ST(MODE_AUTOMATIC)) |
		     (1u << ST(MODE_SERVICE));
	cfg->has_lock = true;
	cfg->moving = true;
	cfg->motion_ops_20 = (uint16_t)((1u << (OP(MOVE_TO) - 0x20u)) |
					(1u << (OP(SET_POSITION) - 0x20u)));
	cfg->features = RADIANT_ACT_FB_PARAMETERS | RADIANT_ACT_FB_HISTORY |
			RADIANT_ACT_FB_AUTOMATIC |
			(ac->feedback == RADIANT_ACT_AERO_FEEDBACK_MEASURED
				 ? RADIANT_ACT_FB_POSITION_SENSING
				 : 0u) |
			(ac->input_records ? RADIANT_ACT_AERO_FB_INPUT_RECORDS : 0u);
	cfg->latency_radiant = ST(LATENCY_C);
	cfg->latency_ble = ST(LATENCY_C);
	cfg->observer_period = RADIANT_ACT_AERO_PERIOD;
}

uint8_t radiant_act_aero_accepted(const struct radiant_act_aero *a,
				  uint8_t target)
{
	uint32_t step = a->cfg.resolution;
	uint32_t got;

	if (a->cfg.npositions != 0u || step == 0u) {
		return target;
	}
	/* (target + step / 2) // step * step, in whole numbers */
	got = (2u * target + step) / (2u * step) * step;
	return got > 100u ? 100u : (uint8_t)got;
}

uint8_t radiant_act_aero_lock_state(const struct radiant_act_aero *a)
{
	return a->lock;
}

static bool listed(const struct radiant_act_aero *a, uint8_t position)
{
	for (uint8_t i = 0; i < a->cfg.npositions; i++) {
		if (a->cfg.positions[i].position == position) {
			return true;
		}
	}
	return false;
}

/* The position of a semantic id: false when the list has none. */
static bool semantic_position(const struct radiant_act_aero *a,
			      int32_t semantic, uint8_t *position)
{
	for (uint8_t i = 0; i < a->cfg.npositions; i++) {
		if (a->cfg.positions[i].semantic == semantic) {
			*position = a->cfg.positions[i].position;
			return true;
		}
	}
	return false;
}

/* Aero._basis: page 1's position basis; `done`, a completion's, where 3 is
 * *already* and an unknown position is reported *assumed*. */
static uint8_t basis(const struct radiant_act_aero *a, bool done)
{
	if (a->lock == LOCK(NOT_VERIFIED) ||
	    a->cfg.feedback == RADIANT_ACT_AERO_FEEDBACK_NONE) {
		return ST(BASIS_ASSUMED);
	}
	if (a->cfg.feedback == RADIANT_ACT_AERO_FEEDBACK_ESTIMATED &&
	    a->no_reference) {
		/* 4.4: before its reference run (triage 2026-12-19) */
		return done ? ST(BASIS_ASSUMED) : POS_BASIS_UNKNOWN;
	}
	return a->cfg.feedback == RADIANT_ACT_AERO_FEEDBACK_MEASURED
		       ? ST(BASIS_MEASURED)
		       : ST(BASIS_ESTIMATED);
}

/* ── Procedures of the element's own ────────────────────────────────────── */

static struct radiant_act_proc *own_proc(struct radiant_act_core *c,
					 uint8_t slot, uint8_t opcode,
					 uint8_t cls, uint8_t rank)
{
	struct radiant_act_proc *p = radiant_act_proc_new(c);

	p->slot = slot;
	p->opcode = opcode;
	p->f.opcode = opcode;
	p->cls = cls;
	p->transport = RADIANT_ACT_TRANSPORT_RADIANT;
	p->arrived = c->now;
	p->reported = true;
	p->rank = rank;
	return p;
}

/* The lock motion's procedure while it is the one in the pool. */
static struct radiant_act_proc *lock_proc(struct radiant_act_core *c)
{
	struct radiant_act_aero *a = aero_of(c);
	struct radiant_act_proc *p;

	if (a->lock_proc == RADIANT_ACT_NO_PROC) {
		return NULL;
	}
	p = radiant_act_proc_at(c, a->lock_proc);
	if (p == NULL || !p->used || p->serial != a->lock_serial) {
		return NULL;
	}
	return p;
}

static bool is_lock_motion(struct radiant_act_core *c,
			   const struct radiant_act_proc *m)
{
	return m != NULL && lock_proc(c) == m;
}

static void lock_event(struct radiant_act_core *c, uint8_t slot)
{
	uint8_t ev[2] = { aero_of(c)->lock, slot };

	(void)radiant_act_log_event(c, RADIANT_ACT_EV_LOCK_CHANGED, ev, 2);
}

/* ── Motion ─────────────────────────────────────────────────────────────── */

static double rate_to(const struct radiant_act_aero *a, uint8_t target)
{
	return (double)target > a->position ? a->rate_up : a->rate_home;
}

/* A motion's own scratch (p->data) for a STOP (owner ruling 2026-12-19,
 * actuator 9): where it began + 1 (0 not known), where a STOP's own motion
 * goes after it + 1 (0 nowhere), whether it is a STOP's own motion, and
 * whether it is the element's fallback to its safe position (a low battery,
 * lost inputs, communication loss: review d55671e7 01). Where it began is
 * the last settled position: a STOP's return and every move that supersedes
 * one carry it until something settles (review d55671e7 08). */
#define D_FROM     0
#define D_THEN     1
#define D_RETURN   2
#define D_FALLBACK 3

/* c->fallback_waits: the element's own fallbacks that came due in teach and run
 * when it ends, if what caused them still holds (actuator 16.6). */
#define WAITS_BATTERY 0x01u
#define WAITS_INPUTS  0x02u

/* Aero._from: where a motion begins, for a STOP's return: the start of the
 * motion it supersedes, else the position now. */
static int32_t from_of(struct radiant_act_core *c,
		       const struct radiant_act_proc *p)
{
	const struct radiant_act_proc *old = radiant_act_motion(c);

	if (old != NULL && old != p && !radiant_act_proc_terminal(old) &&
	    old->data[D_FROM] != 0) {
		return old->data[D_FROM] - 1;
	}
	return round_pos(aero_of(c)->position);
}

/* Aero._to_safe (owner ruling 44): a move to the fallback position, the
 * safe state, which a critical battery does not refuse. */
static bool to_safe(const struct radiant_act_aero *a, uint8_t target)
{
	return !a->cfg.fallback_hold && target == a->cfg.fallback_position;
}

/* Where the element is going, or is. */
static double bound_for(const struct radiant_act_aero *a)
{
	return a->has_target ? (double)a->target : a->position;
}

/* A command, or the rider at the element, sends it to `target`: away from the
 * fallback position it is no longer *at fallback* (actuator 9, owner ruling
 * 88); where it was going already changes nothing. */
static void sent_to(struct radiant_act_core *c, uint8_t target)
{
	const struct radiant_act_aero *a = aero_of(c);

	if (fabs_(bound_for(a) - (double)target) >= 0.5 && !to_safe(a, target) &&
	    radiant_act_left_fallback(c)) {
		radiant_act_state_page_changed(c);
	}
}

/* Aero._move: the motion guards, supersession, then the new target. A low
 * battery is a warning (owner rulings 43, 44): the fallback runs and the
 * rider may override it; the motion gate refuses only at critical, and
 * never a move to the safe state. */
static void move(struct radiant_act_core *c, struct radiant_act_proc *p,
		 uint8_t target, bool lock_motion)
{
	struct radiant_act_aero *a = aero_of(c);

	int32_t start;

	if (!lock_motion &&
	    radiant_act_motion_gate(c, p, !to_safe(a, target), false, false)) {
		return;
	}
	sent_to(c, target);
	start = from_of(c, p);
	radiant_act_supersede_motion(c, p);
	p->data[D_FROM] = start + 1;
	a->has_target = true;
	a->target = target;
	if (fabs_(a->position - (double)target) < 0.5) {
		a->has_target = false;
		if (!lock_motion) {
			radiant_act_done(c, p, ST(BASIS_ALREADY));
		}
		return;
	}
	if (!p->reported || p->state != ST(EXECUTING)) {
		radiant_act_set(c, p, ST(EXECUTING), R(NONE), 0,
				remaining_s(fabs_(a->position - (double)target) /
					    rate_to(a, target)));
	}
}

/* ── The lock (4.5) ─────────────────────────────────────────────────────── */

static void lock_reached(struct radiant_act_core *c)
{
	struct radiant_act_aero *a = aero_of(c);
	struct radiant_act_proc *p = lock_proc(c);

	a->lock = a->cfg.feedback == RADIANT_ACT_AERO_FEEDBACK_NONE ||
				  a->no_reference
			  ? LOCK(NOT_VERIFIED)
			  : LOCK(VERIFIED);
	lock_event(c, RADIANT_ACT_COMPONENT);
	a->lock_proc = RADIANT_ACT_NO_PROC;
	a->has_target = false;
	if (p != NULL && !radiant_act_proc_terminal(p) &&
	    p->slot != RADIANT_ACT_COMPONENT) {
		p->executed = true;
		radiant_act_set(c, p, ST(COMPLETED), basis(a, true), -1, -1);
	} else if (p != NULL && radiant_act_motion(c) == p) {
		c->motion = RADIANT_ACT_NO_PROC;
	}
	radiant_act_state_page_changed(c);
}

static uint8_t lock_at(const struct radiant_act_aero *a)
{
	return a->cfg.lock_where_it_is ? round_pos(a->position)
				       : a->cfg.lock_position;
}

static void start_lock_motion(struct radiant_act_core *c,
			      struct radiant_act_proc *p)
{
	struct radiant_act_aero *a = aero_of(c);
	uint8_t at = lock_at(a);

	a->lock = LOCK(MOVING);
	a->lock_proc = radiant_act_proc_index(c, p);
	a->lock_serial = p->serial;
	lock_event(c, p->slot);
	if (fabs_(a->position - (double)at) < 0.5) {
		sent_to(c, at);
		lock_reached(c);
		return;
	}
	p->executed = true;
	move(c, p, at, true);
}

static void op_lock(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_aero *a = aero_of(c);

	if (a->lock == LOCK(VERIFIED) || a->lock == LOCK(NOT_VERIFIED)) {
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return;
	}
	if (c->teach && a->lock != LOCK(MOVING) && !a->cfg.lock_where_it_is &&
	    fabs_(a->position - (double)lock_at(a)) >= 0.5) {
		/* 16.6: no command starts a motion in teach */
		radiant_act_set(c, p, ST(BLOCKED), R(MODE), -1, -1);
		return;
	}
	c->locked = true;
	radiant_act_void_undecided(c);
	nvm_lock(c);
	start_lock_motion(c, p);
}

/* Aero._end_lock_motion_for_unlock: true when UNLOCK was refused. */
static bool end_lock_motion_for_unlock(struct radiant_act_core *c,
				       struct radiant_act_proc *p)
{
	struct radiant_act_aero *a = aero_of(c);
	struct radiant_act_proc *m;

	if (a->lock_proc == RADIANT_ACT_NO_PROC || a->lock != LOCK(MOVING)) {
		return false;
	}
	/* OWNER-PENDING: UNLOCK while the lock motion is in progress
	 * (RADIANT_ACT_AERO_UNLOCK_DURING_LOCK_MOTION, the one switch). */
#if RADIANT_ACT_AERO_UNLOCK_DURING_LOCK_MOTION == RADIANT_ACT_AERO_UNLOCK_REFUSE
	(void)m;
	radiant_act_set(c, p, ST(BLOCKED), R(BUSY), -1, -1);
	return true;
#else
	(void)p;
	m = lock_proc(c);
	a->lock_proc = RADIANT_ACT_NO_PROC;
#if RADIANT_ACT_AERO_UNLOCK_DURING_LOCK_MOTION == RADIANT_ACT_AERO_UNLOCK_CANCEL
	if (m != NULL && radiant_act_motion(c) == m &&
	    !radiant_act_proc_terminal(m)) {
		a->has_target = false;   /* Aero.stop_motion */
		(void)radiant_act_left_fallback(c); /* ended part way (9) */
		if (m->slot != RADIANT_ACT_COMPONENT) {
			radiant_act_set(c, m, ST(CANCELLED), R(NONE), -1, -1);
		} else {
			c->motion = RADIANT_ACT_NO_PROC;
		}
	}
#else
	(void)m;
#endif
	return false;
#endif
}

static void op_unlock(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_aero *a = aero_of(c);

	if (a->lock == LOCK(UNLOCKED)) {
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return;
	}
	if (radiant_act_activity(c) != ST(STATIONARY)) {
		radiant_act_set(c, p, ST(BLOCKED), R(NOT_STATIONARY), -1, -1);
		return;
	}
	if (end_lock_motion_for_unlock(c, p)) {
		return;
	}
	c->locked = false;
	nvm_lock(c);
	a->lock = LOCK(UNLOCKED);
	lock_event(c, p->slot);
	radiant_act_state_page_changed(c);
	radiant_act_done(c, p, ST(BASIS_MEASURED));
}

void radiant_act_aero_lock_local(struct radiant_act_core *c,
				 radiant_act_ms_t now)
{
	struct radiant_act_aero *a = aero_of(c);

	c->now = now;
	if (a->lock == LOCK(VERIFIED) || a->lock == LOCK(NOT_VERIFIED)) {
		return;
	}
	c->locked = true;
	radiant_act_void_undecided(c);
	nvm_lock(c);
	start_lock_motion(c, own_proc(c, RADIANT_ACT_LOCAL, OP(LOCK), CLS(MODE),
				      RADIANT_ACT_RANK_RIDER));
}

/* ── Automation and the guards (4.6) ────────────────────────────────────── */

static void moves_push(struct radiant_act_aero *a, radiant_act_ms_t now)
{
	if (a->moves_n == RADIANT_ACT_AERO_MOVES) {
		/* the oldest goes: the guard only compares the count with a
		 * limit of at most RADIANT_ACT_AERO_MOVES */
		a->moves_head = (uint16_t)((a->moves_head + 1u) %
					   RADIANT_ACT_AERO_MOVES);
		a->moves_n--;
	}
	a->moves[(a->moves_head + a->moves_n) % RADIANT_ACT_AERO_MOVES] =
		(uint32_t)now;
	a->moves_n++;
}

/* Aero._auto_move: the element's own move (its automation, a fallback). */
static bool auto_move(struct radiant_act_core *c, uint8_t target,
		      uint8_t reason, bool guard, bool is_fallback)
{
	struct radiant_act_aero *a = aero_of(c);
	struct radiant_act_proc *p;
	uint8_t ev[3];
	int32_t start;

	if (guard) {
		int64_t dwell = 100 * param_or(c, RADIANT_ACT_AERO_P_MIN_DWELL, 0);

		if (a->has_last_auto && c->now - a->last_auto < dwell) {
			return false;
		}
		while (a->moves_n != 0u &&
		       (uint32_t)c->now - a->moves[a->moves_head] >= 60000u) {
			a->moves_head = (uint16_t)((a->moves_head + 1u) %
						   RADIANT_ACT_AERO_MOVES);
			a->moves_n--;
		}
		if (a->moves_n >= param_or(c, RADIANT_ACT_AERO_P_MAX_MOVES,
					   RADIANT_ACT_AERO_MAX_MOVES_DEFAULT)) {
			return false;
		}
	}
	ev[0] = reason;
	ev[1] = round_pos(a->position);
	ev[2] = target;
	p = own_proc(c, RADIANT_ACT_COMPONENT, OP(MOVE_TO), CLS(MOTION),
		     RADIANT_ACT_RANK_AUTOMATION);
	p->f.p[0] = target;
	p->f.present = 1u;
	start = from_of(c, p);
	radiant_act_supersede_motion(c, p);
	p->data[D_FROM] = start + 1;
	p->data[D_FALLBACK] = is_fallback ? 1 : 0;
	a->has_target = true;
	a->target = target;
	p->state = ST(EXECUTING);
	/* OWNER-PENDING: the fallback move counts towards the minimum dwell
	 * (and the moves per minute): last_auto is set for a guarded and an
	 * unguarded move alike, as in the model. */
	a->has_last_auto = true;
	a->last_auto = c->now;
	moves_push(a, c->now);
	c->decision_reason = reason;
	c->has_target_rank = true;
	c->target_rank = RADIANT_ACT_RANK_AUTOMATION;
	(void)radiant_act_log_event(c, RADIANT_ACT_EV_AUTOMATIC_CHANGE, ev, 3);
	return true;
}

/* A commanded fallback: *hold* moves nothing (declaration 16 bit 5). */
static void fallback_move(struct radiant_act_core *c, uint8_t reason)
{
	struct radiant_act_aero *a = aero_of(c);

	if (!a->cfg.fallback_hold) {
		(void)auto_move(c, a->cfg.fallback_position, reason, false,
				true);
	}
}

static void fallback_event(struct radiant_act_core *c, uint8_t cause)
{
	uint8_t ev[2] = {
		cause, (uint8_t)param_or(c, RADIANT_ACT_P_COMM_LOSS_BEHAVIOUR, 0)
	};

	(void)radiant_act_log_event(c, RADIANT_ACT_EV_FALLBACK, ev, 2);
}

static uint32_t input_timeout_ms(const struct radiant_act_core *c)
{
	return 10u * (uint32_t)param_or(c, RADIANT_ACT_P_LISTEN_TIMEOUT,
					RADIANT_ACT_AERO_INPUT_TIMEOUT_DEFAULT);
}

static uint8_t validity(const struct radiant_act_core *c,
			const struct radiant_act_aero_input *in)
{
	return c->now - in->t <= (int64_t)input_timeout_ms(c) ? 0u : 2u;
}

static bool inputs_all_fresh(const struct radiant_act_core *c,
			     const struct radiant_act_aero *a)
{
	bool any = false;

	for (uint8_t i = 0; i < a->ninputs; i++) {
		if (!a->inputs[i].used) {
			continue;
		}
		any = true;
		if (validity(c, &a->inputs[i]) != 0u) {
			return false;
		}
	}
	return any;
}

/* Aero._inputs_lost: in automatic mode the fallback runs (4.6 rule 1). */
static void inputs_lost(struct radiant_act_core *c)
{
	if (c->mode == ST(MODE_AUTOMATIC) && !c->locked) {
		c->decision_reason = RADIANT_ACT_AERO_DR_INPUT_LOST;
		fallback_event(c, 1);
		fallback_move(c, RADIANT_ACT_AERO_DR_INPUT_LOST);
	}
}

static void inputs(struct radiant_act_core *c, bool fresh)
{
	struct radiant_act_aero *a = aero_of(c);
	bool was = a->has_fresh;

	if (fresh) {
		c->fallback_waits &= (uint8_t)~WAITS_INPUTS;
		if (!a->has_fresh) {
			a->has_fresh = true;
			a->fresh_t = c->now;
		}
		return;
	}
	a->has_fresh = false;
	if (was && c->teach) {
		if (c->mode == ST(MODE_AUTOMATIC) ||
		    c->mode_before_setup == ST(MODE_AUTOMATIC)) {
			c->fallback_waits |= WAITS_INPUTS;
		}
	} else if (was) {
		inputs_lost(c);
	}
}

void radiant_act_aero_inputs(struct radiant_act_core *c, radiant_act_ms_t now,
			     bool fresh)
{
	c->now = now;
	inputs(c, fresh);
}

bool radiant_act_aero_hear_input(struct radiant_act_core *c,
				 radiant_act_ms_t now, uint8_t quantity,
				 uint16_t value, uint8_t source,
				 uint32_t age_ms, bool used)
{
	struct radiant_act_aero *a = aero_of(c);
	struct radiant_act_aero_input *in = NULL;

	c->now = now;
	for (uint8_t i = 0; i < a->ninputs; i++) {
		if (a->inputs[i].quantity == quantity) {
			in = &a->inputs[i];
			break;
		}
	}
	if (in == NULL) {
		if (a->ninputs == RADIANT_ACT_AERO_INPUTS) {
			return false;
		}
		in = &a->inputs[a->ninputs++];
		in->quantity = quantity;
	}
	in->value = value;
	in->t = now - (int64_t)age_ms;
	in->source = source & 3u;
	in->used = used;
	if (inputs_all_fresh(c, a)) {
		inputs(c, true);
	}
	return true;
}

/* _Moving.motion_gate without its report, for the element's own control
 * (slot LOCAL: the rider's role): a low battery the rider may override, a
 * critical one refuses (owner ruling 43) but a move to the safe state
 * (owner ruling 44). */
static bool gate_refuses(struct radiant_act_core *c, bool safe)
{
	if (c->locked) {
		return true;
	}
	if (c->mode == ST(MODE_TRANSPORT) || c->mode == ST(MODE_STORAGE) ||
	    c->mode == ST(MODE_SETUP) || c->mode == ST(MODE_SERVICE) ||
	    c->teach) {
		return true;
	}
	return radiant_act_fault_bit(c) ||
	       (!safe && radiant_act_battery_critical(c));
}

struct radiant_act_proc *radiant_act_aero_local_move(struct radiant_act_core *c,
						     radiant_act_ms_t now,
						     uint8_t target)
{
	struct radiant_act_aero *a = aero_of(c);
	struct radiant_act_proc *p;

	c->now = now;
	if ((a->cfg.npositions != 0u && !listed(a, target)) ||
	    gate_refuses(c, to_safe(a, radiant_act_aero_accepted(a, target)))) {
		return NULL;    /* 4.9: a discrete element moves to a listed one */
	}
	p = own_proc(c, RADIANT_ACT_LOCAL, OP(MOVE_TO), CLS(MOTION),
		     RADIANT_ACT_RANK_RIDER);
	p->f.p[0] = target;
	p->f.present = 1u;
	move(c, p, radiant_act_aero_accepted(a, target), false);
	radiant_act_override_note(c, p);
	return p;
}

bool radiant_act_aero_automatic(struct radiant_act_core *c, radiant_act_ms_t now,
				uint8_t target, uint8_t reason, int trigger)
{
	struct radiant_act_aero *a = aero_of(c);

	c->now = now;
	/* a low battery: the element stays at its fallback (4.9); owner
	 * ruling 43 lets the rider override it, not the automation */
	if (c->mode != ST(MODE_AUTOMATIC) || c->teach || c->locked ||
	    radiant_act_override_active(c) || !a->has_fresh ||
	    radiant_act_battery_low(c) ||
	    (a->cfg.npositions != 0u && !listed(a, target))) {
		return false;   /* 4.9: a discrete element moves to a listed one */
	}
	if (trigger >= 0) {
		a->has_trigger = true;
		a->trigger = (uint8_t)trigger;
	}
	if (!auto_move(c, target, reason, true, false)) {
		return false;
	}
	/* no longer where the fallback put it (owner ruling 83) */
	if ((a->cfg.fallback_hold || target != a->cfg.fallback_position) &&
	    radiant_act_left_fallback(c)) {
		radiant_act_state_page_changed(c);
	}
	return true;
}

void radiant_act_aero_jam(struct radiant_act_core *c, radiant_act_ms_t now)
{
	struct radiant_act_aero *a = aero_of(c);
	struct radiant_act_proc *m = radiant_act_motion(c);
	const struct radiant_act_fault fault = {
		.severity = 2,     /* not working */
		.part = 5,         /* mechanism (2.14, owner ruling 22) */
		.failure = 5,      /* jammed or stalled */
		.maker_code = 0xFF,
	};

	c->now = now;
	/* A jam ends with CLEAR_FAULT (handle) or a restart (on_power_loss),
	 * triage 2026-12-19: the element then moves again. */
	a->jam = true;
	if (m != NULL && !radiant_act_proc_terminal(m)) {
		if (is_lock_motion(c, m)) {
			a->lock = LOCK(FAILED);
			a->lock_proc = RADIANT_ACT_NO_PROC;
			lock_event(c, RADIANT_ACT_COMPONENT);
		}
		a->has_target = false;
		if (m->slot != RADIANT_ACT_COMPONENT) {
			radiant_act_set(c, m, ST(FAILED), R(FAULT), -1, -1);
		}
		c->motion = RADIANT_ACT_NO_PROC;
	}
	radiant_act_raise_fault(c, &fault, true);
}

void radiant_act_aero_reference_done(struct radiant_act_core *c,
				    radiant_act_ms_t now)
{
	struct radiant_act_aero *a = aero_of(c);

	c->now = now;
	if (a->no_reference) {
		a->no_reference = false;
		radiant_act_state_page_changed(c);
	}
}

/* ── The sample automation ──────────────────────────────────────────────── */

void radiant_act_aero_sample_init(struct radiant_act_aero_sample *s,
				  uint16_t deploy_cms, uint16_t stow_cms,
				  uint8_t deployed, uint8_t stowed)
{
	memset(s, 0, sizeof(*s));
	s->deploy_cms = deploy_cms;
	s->stow_cms = stow_cms < deploy_cms ? stow_cms : deploy_cms;
	s->deployed = deployed;
	s->stowed = stowed;
}

bool radiant_act_aero_sample_run(struct radiant_act_aero_sample *s,
				 struct radiant_act_core *c,
				 radiant_act_ms_t now)
{
	struct radiant_act_aero *a = aero_of(c);
	const struct radiant_act_aero_input *speed = NULL;
	bool want;
	uint8_t target;

	c->now = now;
	for (uint8_t i = 0; i < a->ninputs; i++) {
		if (a->inputs[i].quantity == RADIANT_ACT_AERO_Q_WHEEL_SPEED) {
			speed = &a->inputs[i];
		}
	}
	/* a stale input is never used (2.13): the guards' fallback runs */
	if (speed == NULL || validity(c, speed) != 0u) {
		return false;
	}
	if (speed->value >= s->deploy_cms) {
		want = true;
	} else if (speed->value <= s->stow_cms) {
		want = false;
	} else if (s->known) {
		want = s->wants_deployed;   /* inside the hysteresis band */
	} else {
		return false;
	}
	target = want ? s->deployed : s->stowed;
	if ((a->has_target && a->target == target) ||
	    (!a->has_target && round_pos(a->position) == target)) {
		s->known = true;            /* already there: no change to make */
		s->wants_deployed = want;
		return false;
	}
	if (!radiant_act_aero_automatic(c, now, target,
					RADIANT_ACT_AERO_DR_SPEED,
					RADIANT_ACT_AERO_Q_WHEEL_SPEED)) {
		return false;
	}
	s->known = true;
	s->wants_deployed = want;
	return true;
}

/* ── Hooks ──────────────────────────────────────────────────────────────── */

static bool validate(struct radiant_act_core *c, struct radiant_act_proc *p,
		     uint8_t *state, uint8_t *reason)
{
	struct radiant_act_aero *a = aero_of(c);
	uint8_t at;

	if (p->opcode == OP(MOVE_TO) &&
	    (p->f.p[0] > 100 ||
	     (a->cfg.npositions != 0u && !listed(a, (uint8_t)p->f.p[0])))) {
		*state = ST(REJECTED);
		*reason = R(OUT_OF_RANGE);
		return true;
	}
	if (p->opcode == OP(SET_POSITION) &&
	    !semantic_position(a, p->f.p[0], &at)) {
		*state = ST(REJECTED);
		*reason = R(OUT_OF_RANGE);
		return true;
	}
	return false;
}

static bool handle(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_aero *a = aero_of(c);
	uint8_t at = 0;

	switch (p->opcode) {
	case OP(MOVE_TO):
		move(c, p, radiant_act_aero_accepted(a, (uint8_t)p->f.p[0]),
		     false);
		return true;
	case OP(SET_POSITION):
		(void)semantic_position(a, p->f.p[0], &at);
		move(c, p, at, false);
		return true;
	case OP(LOCK):
		op_lock(c, p);
		return true;
	case OP(UNLOCK):
		op_unlock(c, p);
		return true;
	case OP(CLEAR_FAULT):
		/* Aero.op_clear_fault: the jam is a fault CLEAR_FAULT ends (2.14);
		 * the core clears the record */
		if (c->nfaults != 0u) {
			a->jam = false;
		}
		return false;
	default:
		return false;
	}
}

static bool action(struct radiant_act_core *c, struct radiant_act_proc *p,
		   uint8_t act, int32_t value)
{
	struct radiant_act_aero *a = aero_of(c);
	uint8_t at;

	if (act != RADIANT_ACT_A_GOTO) {
		return false;
	}
	/* Aero.do_goto: the value is a semantic id of the list */
	if (!semantic_position(a, value, &at)) {
		radiant_act_set(c, p, ST(REJECTED), R(OUT_OF_RANGE), -1, -1);
		return true;
	}
	move(c, p, at, false);
	return true;
}

/* Aero.stop_motion: the motion stops where it is. The lock motion stopped
 * by the common rule (a manufacturer's motion_policy) is *lock failed*
 * (4.5), never *moving to lock position* with nothing moving. */
static void stop_motion(struct radiant_act_core *c)
{
	struct radiant_act_aero *a = aero_of(c);
	struct radiant_act_proc *m = radiant_act_motion(c);

	if (m != NULL && is_lock_motion(c, m) && a->lock == LOCK(MOVING)) {
		a->lock = LOCK(FAILED);
		a->lock_proc = RADIANT_ACT_NO_PROC;
		lock_event(c, RADIANT_ACT_COMPONENT);
	}
	a->has_target = false;
}

/* Aero._own_move: a STOP's own motion (slot COMPONENT) to `target`, then
 * (`then` >= 0) back to `then`. `origin` (>= 0) is where the motion it
 * replaces began, the last settled position: a return is no settling, so a
 * move that supersedes it, and a STOP of that, still go back there
 * (actuator 9, review d55671e7 08). */
static void own_move(struct radiant_act_core *c, uint8_t target, int32_t then,
		     int32_t origin)
{
	struct radiant_act_aero *a = aero_of(c);
	struct radiant_act_proc *p;

	if (fabs_(a->position - (double)target) < 0.5) {
		if (then >= 0) {
			own_move(c, (uint8_t)then, -1, origin);
		}
		return;
	}
	p = own_proc(c, RADIANT_ACT_COMPONENT, OP(MOVE_TO), CLS(MOTION),
		     RADIANT_ACT_RANK_CONTROLLER);
	p->f.p[0] = target;
	p->f.present = 1u;
	radiant_act_supersede_motion(c, p);
	p->data[D_FROM] = (origin >= 0 ? origin : round_pos(a->position)) + 1;
	p->data[D_THEN] = then + 1;
	p->data[D_RETURN] = 1;
	a->has_target = true;
	a->target = target;
	p->state = ST(EXECUTING);
}

/* Aero.stop_default (owner ruling 2026-12-19, actuator 9): every position
 * is ride-safe (4.3), but one left part way is none the rider chose, and a
 * lock left part way would hold the element still until a stationary
 * unlock. The lock motion finishes, a STOP's own return finishes, the
 * fallback to the safe position finishes (a STOP never reverses it while
 * its cause, a low battery say, still stands: review d55671e7 01), any
 * other move goes back to where it began at once. In teach it stops where it
 * is instead, and so does a return (stop_as, 16.6). */
static uint8_t stop_default(struct radiant_act_core *c,
			    const struct radiant_act_proc *p)
{
	if (is_lock_motion(c, p) || p->data[D_FALLBACK] != 0 ||
	    (p->data[D_RETURN] != 0 && !c->teach)) {
		return RADIANT_ACT_STOP_FINISH;
	}
	return RADIANT_ACT_STOP_RETURN;
}

static bool stop_as(struct radiant_act_core *c, struct radiant_act_proc *p,
		    uint8_t policy)
{
	struct radiant_act_aero *a = aero_of(c);
	bool lock = is_lock_motion(c, p);
	int32_t start = p->data[D_FROM] - 1;
	int32_t target = a->has_target ? a->target : -1;

	if (p->data[D_FALLBACK] != 0 && policy != RADIANT_ACT_STOP_KEEP) {
		/* the fallback is never reversed: a manufacturer's RETURN or
		 * FINISH_RETURN finishes it (review d55671e7 01); its KEEP
		 * stops it where it is */
		policy = RADIANT_ACT_STOP_FINISH;
	}
	if (policy == RADIANT_ACT_STOP_FINISH) {
		return true;                    /* it goes on to its end */
	}
	if (policy == RADIANT_ACT_STOP_KEEP && !lock) {
		return false;
	}
	if (lock) {
		/* the lock is given up, never left *moving to lock position*
		 * with nothing moving (4.5): the element is unlocked. A lock
		 * given up is not driven on to the lock position first: a
		 * FINISH_RETURN there is a RETURN. */
		if (policy == RADIANT_ACT_STOP_FINISH_RETURN) {
			policy = RADIANT_ACT_STOP_RETURN;
		}
		a->lock_proc = RADIANT_ACT_NO_PROC;
		c->locked = false;
		nvm_lock(c);
		a->lock = LOCK(UNLOCKED);
		lock_event(c, RADIANT_ACT_COMPONENT);
		radiant_act_state_page_changed(c);
	}
	a->has_target = false;                  /* stop_motion */
	radiant_act_set(c, p, ST(CANCELLED), R(NONE), -1, -1);
	if (c->teach) {
		return true;                    /* 16.6: no move starts in teach */
	}
	if (policy == RADIANT_ACT_STOP_RETURN && start >= 0) {
		own_move(c, (uint8_t)start, -1, start);
	} else if (policy == RADIANT_ACT_STOP_FINISH_RETURN && target >= 0) {
		own_move(c, (uint8_t)target, start, start);
	}
	return true;
}

static void fallback(struct radiant_act_core *c)
{
	fallback_move(c, RADIANT_ACT_AERO_DR_INPUT_LOST);
}

/* Aero.motion_survives: the common rule (12.12, 9) spares the one motion to
 * the lock position (it passes no gate) and, under a fault or a low battery,
 * the element's own move to its safe position: the fallback, or a STOP's
 * return or an automatic move whose destination is the safe position.
 * Default for the least damage (owner ruling 2026-12-19): a commanded move,
 * an automatic one and a STOP's return elsewhere stop, because an element
 * left part way is still safe and a faulty drive pushed on is not; a move to
 * the lock or the safe position goes on, because that is where stopping
 * would have to go anyway (review d55671e7 01: whether a move is the
 * fallback is kept explicitly, never read from its slot). A low battery is
 * a warning (owner ruling 47, as ruling 44 for every other kind): a rider's
 * move in flight when it becomes low goes on, and stops when it becomes
 * critical. */
static bool motion_survives(struct radiant_act_core *c,
			    const struct radiant_act_proc *p, uint8_t reason)
{
	const struct radiant_act_aero *a = aero_of(c);

	if (is_lock_motion(c, p)) {
		return true;
	}
	if (reason == R(BATTERY) && p->slot != RADIANT_ACT_COMPONENT &&
	    radiant_act_battery_warns(c)) {
		return true;
	}
	if (p->slot != RADIANT_ACT_COMPONENT ||
	    (reason != R(FAULT) && reason != R(BATTERY))) {
		return false;
	}
	return p->data[D_FALLBACK] != 0 ||
	       (!a->cfg.fallback_hold &&
		p->f.p[0] == (int32_t)a->cfg.fallback_position);
}

/* Aero.on_low_battery (owner rulings 43, 47): the element falls back to
 * its safe position when the battery becomes low, and again when it becomes
 * critical. A rider's move in flight when it becomes low has gone on
 * (motion_survives): the rider has overridden the fallback, which does not
 * run for this crossing, then or when the move ends. */
static void on_low_battery(struct radiant_act_core *c)
{
	struct radiant_act_proc *m = radiant_act_motion(c);

	if (radiant_act_battery_warns(c) && m != NULL &&
	    !radiant_act_proc_terminal(m) && !is_lock_motion(c, m) &&
	    m->slot != RADIANT_ACT_COMPONENT) {
		return;
	}
	if (c->teach) {
		c->fallback_waits |= WAITS_BATTERY;
		return;
	}
	if (!c->locked) {
		c->at_fallback = true;
		fallback_event(c, 2);
		fallback_move(c, RADIANT_ACT_AERO_DR_BATTERY);
	}
}

/* Power loss is mechanical; a locked element re-locks at restart (4.5).
 * Power-up: no automatic move until the inputs are fresh (4.6 rule 4). */
static void on_power_loss(struct radiant_act_core *c)
{
	struct radiant_act_aero *a = aero_of(c);

	a->jam = false;         /* a jam ends with the restart (2.14) */
	if (a->cfg.power_loss_moves_to != 0xFFu) {
		a->position = (double)a->cfg.power_loss_moves_to;
	}
	a->has_target = false;
	a->has_fresh = false;
	a->no_reference = a->cfg.feedback != RADIANT_ACT_AERO_FEEDBACK_MEASURED;
	if (c->locked) {
		struct radiant_act_proc *p =
			own_proc(c, RADIANT_ACT_COMPONENT, OP(LOCK), CLS(MODE),
				 RADIANT_ACT_RANK_CONTROLLER);

		a->lock_proc = RADIANT_ACT_NO_PROC;
		start_lock_motion(c, p);
	} else {
		a->lock = LOCK(UNLOCKED);
	}
}

/* A port's boot: the core is up and its lock record restored (c->locked);
 * the mechanism is where it is. As a power cycle (4.5): a locked element
 * returns to its lock position and reports not verified unless it measures
 * its position. */
void radiant_act_aero_restart(struct radiant_act_core *c, radiant_act_ms_t now)
{
	struct radiant_act_aero *a = aero_of(c);
	uint8_t moves_to = a->cfg.power_loss_moves_to;

	c->now = now;
	a->cfg.power_loss_moves_to = 0xFFu;   /* no simulated drop at boot */
	on_power_loss(c);
	a->cfg.power_loss_moves_to = moves_to;
}

static void tick(struct radiant_act_core *c)
{
	struct radiant_act_aero *a = aero_of(c);
	int64_t dt = a->has_last_tick ? c->now - a->last_tick : 0;
	struct radiant_act_proc *m;
	double step;

	a->has_last_tick = true;
	a->last_tick = c->now;
	if (a->ninputs != 0u && a->has_fresh && !inputs_all_fresh(c, a)) {
		inputs(c, false);        /* 4.6 rule 1: an input went stale */
	}
	if (c->fallback_waits != 0u && !c->teach) {
		uint8_t waits = c->fallback_waits;

		c->fallback_waits = 0u;
		if ((waits & WAITS_INPUTS) != 0u) {
			inputs_lost(c);
		}
		if ((waits & WAITS_BATTERY) != 0u && radiant_act_battery_low(c)) {
			on_low_battery(c);
		}
	}
	m = radiant_act_motion(c);
	if (m == NULL || !a->has_target || a->jam) {
		return;
	}
	step = rate_to(a, a->target) * (double)dt;
	if (fabs_((double)a->target - a->position) <= step) {
		a->position = (double)a->target;
		a->has_target = false;
		radiant_act_state_page_changed(c);
		if (is_lock_motion(c, m)) {
			lock_reached(c);
			return;
		}
		if (m->slot == RADIANT_ACT_COMPONENT) {
			/* the element's own (the fallback, a STOP's): no
			 * report, but over, as the suspension's */
			m->state = ST(COMPLETED);
			c->motion = RADIANT_ACT_NO_PROC;
			if (m->data[D_THEN] != 0) {
				own_move(c, (uint8_t)(m->data[D_THEN] - 1), -1,
					 m->data[D_FROM] - 1);
			}
		} else {
			radiant_act_set(c, m, ST(COMPLETED), basis(a, true), -1, -1);
		}
	} else if ((double)a->target > a->position) {
		a->position += step;
	} else {
		a->position -= step;
	}
}

static uint8_t lock_state(struct radiant_act_core *c)
{
	return aero_of(c)->lock;
}

static uint8_t rotation(struct radiant_act_core *c, uint32_t n)
{
	struct radiant_act_aero *a = aero_of(c);

	if (a->cfg.input_records && a->ninputs != 0u && n % 4u == 2u) {
		a->record_n++; /* the next input; kind_page(2) does not step */
		return 2u;
	}
	return 1u;
}

/* ── Pages ──────────────────────────────────────────────────────────────── */

void radiant_act_aero_page1_encode(const struct radiant_act_aero_page1 *p,
				   uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_STATE;
	out[1] = (uint8_t)((p->seq & 0x0Fu) | (uint8_t)((p->mode & 0x0Fu) << 4));
	out[2] = p->requested;
	out[3] = p->position;
	out[4] = (uint8_t)((p->basis & 3u) | (p->moving ? 0x04u : 0u) |
			   (p->fault ? 0x08u : 0u) | (p->override ? 0x10u : 0u) |
			   (p->at_fallback ? 0x20u : 0u) |
			   (p->request_present ? 0x40u : 0u));
	out[5] = (uint8_t)((p->lock & 7u) | ((p->last_state & 0x0Fu) << 3));
	out[6] = p->decision_reason;
	out[7] = 0xFF;
}

int radiant_act_aero_page1_decode(const uint8_t in[8],
				  struct radiant_act_aero_page1 *p)
{
	if (in[0] != RADIANT_ACT_PAGE_STATE) {
		return -EINVAL;
	}
	p->seq = in[1] & 0x0Fu;
	p->mode = in[1] >> 4;
	p->requested = in[2];
	p->position = in[3];
	p->basis = in[4] & 3u;
	p->moving = (in[4] & 0x04u) != 0u;
	p->fault = (in[4] & 0x08u) != 0u;
	p->override = (in[4] & 0x10u) != 0u;
	p->at_fallback = (in[4] & 0x20u) != 0u;
	p->request_present = (in[4] & 0x40u) != 0u;
	p->lock = in[5] & 7u;
	p->last_state = (in[5] >> 3) & 0x0Fu;
	p->decision_reason = in[6];
	return 0;
}

void radiant_act_aero_page1_now(struct radiant_act_core *c,
				struct radiant_act_aero_page1 *p)
{
	struct radiant_act_aero *a = aero_of(c);
	uint8_t state;
	uint8_t slot;

	radiant_act_last(c, &state, &slot);
	p->seq = c->seq;
	p->mode = c->mode;
	p->requested = a->has_target ? a->target : 0xFFu;
	p->position = round_pos(a->position);
	p->basis = basis(a, false);
	p->moving = a->has_target;
	p->fault = radiant_act_fault_bit(c);
	p->override = radiant_act_override_active(c);
	p->at_fallback = c->at_fallback;
	/* page 1 "request present": a requested change is outstanding (owner
	 * ruling 2026-12-19, FC 4.8); it clears, and byte 2 with it, once the
	 * move ends */
	p->request_present = a->has_target;
	p->lock = a->lock;
	p->last_state = state;
	p->decision_reason = c->decision_reason;
}

static void page1(struct radiant_act_core *c, uint8_t out[8])
{
	struct radiant_act_aero_page1 p;

	radiant_act_aero_page1_now(c, &p);
	radiant_act_aero_page1_encode(&p, out);
}

void radiant_act_aero_record_now(struct radiant_act_core *c, uint8_t i,
				 struct radiant_act_record *r)
{
	struct radiant_act_aero *a = aero_of(c);
	const struct radiant_act_aero_input *in = &a->inputs[i];
	int64_t age = c->now - in->t;

	memset(r, 0, sizeof(*r));
	r->quantity = in->quantity;
	r->value = in->value;
	r->validity = validity(c, in);
	r->source = in->source;
	r->calibration = 3;      /* not applicable */
	r->used = in->used;
	r->triggered = a->has_trigger && a->trigger == in->quantity;
	r->age_ms = age > 0xFFFC ? 0xFFFCu : (uint16_t)(age < 0 ? 0 : age);
	r->seq = c->seq;
}

static bool kind_page(struct radiant_act_core *c, uint8_t page, uint8_t out[8])
{
	struct radiant_act_aero *a = aero_of(c);
	struct radiant_act_record r;

	if (page == 2u) {
		if (a->ninputs == 0u) {
			return false;
		}
		/* the record the rotation last stepped to: no side effect, so
		 * the core may build a requested page twice (a dry run) */
		radiant_act_aero_record_now(
			c,
			(uint8_t)(a->record_n == 0u ? a->ninputs - 1u
						    : (a->record_n - 1u) % a->ninputs),
			&r);
		radiant_act_record_encode(2, &r, out);
		return true;
	}
	return false;
}

/* ── Aero Element Data ──────────────────────────────────────────────────── */

int radiant_act_aero_data_encode(const struct radiant_act_aero_data *d,
				 uint8_t *out, size_t cap)
{
	size_t n = 7;
	uint8_t page[8];

	if ((d->flags & ~(RADIANT_ACT_AERO_DATA_F_REASON |
			  RADIANT_ACT_AERO_DATA_F_RECORDS)) != 0u ||
	    d->nrecords > RADIANT_ACT_AERO_INPUTS) {
		return -EINVAL;
	}
	if (d->flags & RADIANT_ACT_AERO_DATA_F_REASON) {
		n++;
	}
	if (d->flags & RADIANT_ACT_AERO_DATA_F_RECORDS) {
		n += 1u + 6u * d->nrecords;
	}
	if (cap < n) {
		return -EINVAL;
	}
	out[0] = (uint8_t)(d->flags & 0xFFu);
	out[1] = (uint8_t)(d->flags >> 8);
	out[2] = d->mode;
	out[3] = d->requested;
	out[4] = d->position;
	out[5] = d->status;
	out[6] = d->lock_and_last;
	n = 7;
	if (d->flags & RADIANT_ACT_AERO_DATA_F_REASON) {
		out[n++] = d->decision_reason;
	}
	if (d->flags & RADIANT_ACT_AERO_DATA_F_RECORDS) {
		out[n++] = d->nrecords;
		for (uint8_t i = 0; i < d->nrecords; i++) {
			radiant_act_record_encode(2, &d->records[i], page);
			memcpy(&out[n], &page[1], 6);
			n += 6;
		}
	}
	return (int)n;
}

int radiant_act_aero_data_decode(const uint8_t *in, size_t len,
				 struct radiant_act_aero_data *d)
{
	size_t pos = 7;

	if (len < 7u) {
		return -EINVAL;
	}
	memset(d, 0, sizeof(*d));
	d->flags = (uint16_t)(in[0] | (in[1] << 8));
	d->mode = in[2];
	d->requested = in[3];
	d->position = in[4];
	d->status = in[5];
	d->lock_and_last = in[6];
	d->decision_reason = 0xFF;
	d->unknown_flag = 0xFF;
	for (uint8_t bit = 0; bit < 16u; bit++) {
		if (!((d->flags >> bit) & 1u)) {
			continue;
		}
		if (bit == 0u) {
			if (len < pos + 1u) {
				return -EINVAL;
			}
			d->decision_reason = in[pos++];
		} else if (bit == 1u) {
			uint8_t count;

			if (len < pos + 1u) {
				return -EINVAL;
			}
			count = in[pos++];
			if (len < pos + 6u * count) {
				return -EINVAL;
			}
			for (uint8_t i = 0; i < count; i++) {
				uint8_t page[8] = { 2 };

				memcpy(&page[1], &in[pos], 6);
				page[7] = 0;
				if (i < RADIANT_ACT_AERO_INPUTS) {
					(void)radiant_act_record_decode(
						page, &d->records[i]);
				}
				pos += 6u;
			}
			d->nrecords = count > RADIANT_ACT_AERO_INPUTS
					      ? RADIANT_ACT_AERO_INPUTS
					      : count;
		} else {
			d->unknown_flag = bit;
			break;
		}
	}
	return 0;
}

int radiant_act_aero_data(struct radiant_act_core *c, uint8_t *out, size_t cap)
{
	struct radiant_act_aero *a = aero_of(c);
	uint8_t p1[8];
	struct radiant_act_aero_data d;

	memset(&d, 0, sizeof(d));
	page1(c, p1);
	d.flags = RADIANT_ACT_AERO_DATA_F_REASON;
	d.mode = c->mode;
	d.requested = p1[2];
	d.position = p1[3];
	d.status = p1[4];
	d.lock_and_last = p1[5];
	d.decision_reason = c->decision_reason;
	if (a->cfg.input_records && a->ninputs != 0u) {
		d.flags |= RADIANT_ACT_AERO_DATA_F_RECORDS;
		d.nrecords = a->ninputs;
		for (uint8_t i = 0; i < a->ninputs; i++) {
			radiant_act_aero_record_now(c, i, &d.records[i]);
		}
	}
	return radiant_act_aero_data_encode(&d, out, cap);
}

/* ── Declarations (4.3) ─────────────────────────────────────────────────── */

void radiant_act_aero_decl16_encode(const struct radiant_act_aero_decl16 *d,
				    uint8_t out[8])
{
	uint8_t v[5] = {
		d->type,
		(uint8_t)((d->feedback & 3u) | ((d->power_loss & 3u) << 2) |
			  (d->discrete ? 0x10u : 0u) |
			  (d->fallback_hold ? 0x20u : 0u) |
			  (d->lock_where_it_is ? 0x40u : 0u) |
			  (d->home_lowest ? 0x80u : 0u)),
		d->resolution,
		d->fallback_position,
		d->lock_position,
	};

	radiant_act_p57_encode(RADIANT_ACT_AERO_DECL_ELEMENT, v, sizeof(v), out);
}

int radiant_act_aero_decl16_decode(const uint8_t in[8],
				   struct radiant_act_aero_decl16 *d)
{
	if (in[0] != RADIANT_ACT_PAGE_DECLARATION ||
	    in[1] != RADIANT_ACT_AERO_DECL_ELEMENT) {
		return -EINVAL;
	}
	d->type = in[2];
	d->feedback = in[3] & 3u;
	d->power_loss = (in[3] >> 2) & 3u;
	d->discrete = (in[3] & 0x10u) != 0u;
	d->fallback_hold = (in[3] & 0x20u) != 0u;
	d->lock_where_it_is = (in[3] & 0x40u) != 0u;
	d->home_lowest = (in[3] & 0x80u) != 0u;
	d->resolution = in[4];
	d->fallback_position = in[5];
	d->lock_position = in[6];
	return 0;
}

void radiant_act_aero_decl17_encode(uint8_t rises, uint8_t falls,
				    uint8_t out[8])
{
	uint8_t v[2] = { rises, falls };

	radiant_act_p57_encode(RADIANT_ACT_AERO_DECL_EFFECTS, v, sizeof(v), out);
}

void radiant_act_aero_decl18_encode(uint16_t home_to_full_ms,
				    uint16_t full_to_home_ms, uint8_t out[8])
{
	uint8_t v[4];

	radiant_act_put_le(v, home_to_full_ms, 2);
	radiant_act_put_le(&v[2], full_to_home_ms, 2);
	radiant_act_p57_encode(RADIANT_ACT_AERO_DECL_TIMES, v, sizeof(v), out);
}

void radiant_act_aero_decl19_encode(uint8_t index, uint8_t count,
				    uint8_t position, uint8_t semantic,
				    uint8_t out[8])
{
	uint8_t v[4] = { index, count, position, semantic };

	radiant_act_p57_encode(RADIANT_ACT_AERO_DECL_POSITION, v, sizeof(v), out);
}

void radiant_act_aero_decl20_encode(uint8_t triggers, uint8_t out[8])
{
	radiant_act_p57_encode(RADIANT_ACT_AERO_DECL_TRIGGERS, &triggers, 1, out);
}

static bool declaration(struct radiant_act_core *c, uint8_t i, uint8_t out[8])
{
	struct radiant_act_aero *a = aero_of(c);
	const struct radiant_act_aero_config *ac = &a->cfg;

	switch (i) {
	case 0: {
		struct radiant_act_aero_decl16 d = {
			.type = ac->element_type,
			.feedback = ac->feedback,
			.power_loss = ac->power_loss,
			.discrete = ac->npositions != 0u,
			.fallback_hold = ac->fallback_hold,
			.lock_where_it_is = ac->lock_where_it_is,
			.home_lowest = ac->home_lowest,
			/* 4.3 byte 4: the resolution, or the number of
			 * positions of a discrete element */
			.resolution = ac->npositions != 0u ? ac->npositions
							   : ac->resolution,
			.fallback_position = ac->fallback_position,
			.lock_position = ac->lock_position,
		};

		radiant_act_aero_decl16_encode(&d, out);
		return true;
	}
	case 1:
		radiant_act_aero_decl17_encode(ac->rises, ac->falls, out);
		return true;
	case 2:
		/* the declared times themselves (Aero._full_travel_ms rounds
		 * 100 / rate back to them) */
		radiant_act_aero_decl18_encode(ac->home_to_full_ms,
					       ac->full_to_home_ms, out);
		return true;
	default:
		break;
	}
	i = (uint8_t)(i - 3u);
	if (i < ac->npositions) {
		radiant_act_aero_decl19_encode(i, ac->npositions,
					       ac->positions[i].position,
					       ac->positions[i].semantic, out);
		return true;
	}
	if (i == ac->npositions && ac->triggers != 0u) {
		radiant_act_aero_decl20_encode(ac->triggers, out);
		return true;
	}
	return false;
}

/* ── Control Point bodies ───────────────────────────────────────────────── */

static size_t body2(uint8_t op, uint8_t v, uint8_t reason, uint8_t out[3])
{
	out[0] = op;
	out[1] = v;
	if (reason == 0xFFu) {
		return 2;
	}
	out[2] = reason;
	return 3;
}

size_t radiant_act_aero_move_to_body(uint8_t percent, uint8_t reason,
				     uint8_t out[3])
{
	return body2(OP(MOVE_TO), percent, reason, out);
}

size_t radiant_act_aero_set_position_body(uint8_t semantic, uint8_t reason,
					  uint8_t out[3])
{
	return body2(OP(SET_POSITION), semantic, reason, out);
}

/* ── The kind ───────────────────────────────────────────────────────────── */

#define PD_AERO (RADIANT_ACT_PD_WRITABLE | RADIANT_ACT_PD_PERSISTS | \
		 RADIANT_ACT_PD_STATIONARY | RADIANT_ACT_PD_HAS_MIN | \
		 RADIANT_ACT_PD_HAS_MAX | RADIANT_ACT_PD_HAS_DEF)

static const struct radiant_act_param_def aero_params[] = {
	{ RADIANT_ACT_AERO_P_MIN_DWELL, RADIANT_ACT_T_U16, RADIANT_ACT_U_100MS,
	  PD_AERO, RADIANT_ACT_SETCLS_CONFIG, 0, 2, 0, 600, 0,
	  RADIANT_ACT_AERO_MIN_DWELL_DEFAULT, "minimum dwell", NULL },
	{ RADIANT_ACT_AERO_P_MAX_MOVES, RADIANT_ACT_T_U8, RADIANT_ACT_U_NONE,
	  PD_AERO, RADIANT_ACT_SETCLS_CONFIG, 0, 1, 1, 250, 0,
	  RADIANT_ACT_AERO_MAX_MOVES_DEFAULT, "max moves per minute", NULL },
};

const struct radiant_act_kind_ops radiant_act_aero_ops = {
	.params = aero_params,
	.nparams = 2,
	.validate = validate,
	.handle = handle,
	.action = action,
	.stop_motion = stop_motion,
	.motion_survives = motion_survives,
	.stop_default = stop_default,
	.stop_as = stop_as,
	.fallback = fallback,
	.on_low_battery = on_low_battery,
	.on_power_loss = on_power_loss,
	.tick = tick,
	.lock_state = lock_state,
	.page1 = page1,
	.kind_page = kind_page,
	.rotation = rotation,
	.declaration = declaration,
};
