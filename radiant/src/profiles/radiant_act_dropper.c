/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_dropper.c - the dropper seatpost kind (docs/radiant-actuator.md
 * section 24) on radiant_act_core. See radiant_act_dropper.h.
 *
 * Provenance: this project's own specification; the reference model is
 * tools/ant_component.py class Dropper, followed rule for rule (its float
 * position included, so the parity transcripts of tools/ec_kind_parity.py
 * match byte for byte). No ANT+ document was read for it.
 */
#include <errno.h>
#include <string.h>

#include <radiant/radiant_act_dropper.h>

#define ST(x)  RADIANT_ACT_##x
#define R(x)   RADIANT_ACT_R_##x
#define OP(x)  RADIANT_ACT_OP_##x
#define CLS(x) RADIANT_ACT_CLS_##x
#define REL(x) RADIANT_ACT_DROPPER_REL_##x
#define END(x) RADIANT_ACT_DROPPER_END_##x

static struct radiant_act_dropper *post_of(struct radiant_act_core *c)
{
	return c->kind_state;
}

static bool powered(const struct radiant_act_dropper *d)
{
	return d->cfg.post_type == RADIANT_ACT_DROPPER_POWERED;
}

/* ── Numbers without libm ───────────────────────────────────────────────── */

static double fabs_(double x)
{
	return x < 0.0 ? -x : x;
}

/* Python's round() of a position (0-100): half to even. */
static uint8_t round_pct(double x)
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

/* A kind parameter's value, or `dflt`. */
static int64_t param_or(struct radiant_act_core *c, uint8_t pid, int64_t dflt)
{
	int64_t v;

	return radiant_act_param(c, pid, &v) ? v : dflt;
}

/* ── Configuration ──────────────────────────────────────────────────────── */

void radiant_act_dropper_config_defaults(struct radiant_act_dropper_config *dc)
{
	memset(dc, 0, sizeof(*dc));
	dc->post_type = RADIANT_ACT_DROPPER_HYDRAULIC;
	dc->position_sensing = true;
	dc->travel = 1500;
	dc->max_release = 0;
	dc->default_release = REL(LATCHED);
	dc->rate_pct_ms = 0.2;
}

void radiant_act_dropper_init(struct radiant_act_dropper *d,
			      const struct radiant_act_dropper_config *dc)
{
	memset(d, 0, sizeof(*d));
	d->cfg = *dc;
	d->position = 100.0;
	d->force = 1;
	d->rp = RADIANT_ACT_NO_PROC;
	/* 24.2: a real sensing post knows nothing until its first reading */
	d->known = dc->simulated || !dc->position_sensing;
}

/* Dead reckoning moves the position: a simulated post, or one with no
 * position sensing (its basis is *assumed*). */
static bool reckons(const struct radiant_act_dropper *d)
{
	return d->cfg.simulated || !d->cfg.position_sensing;
}

void radiant_act_dropper_configure(const struct radiant_act_dropper_config *dc,
				   struct radiant_act_config *cfg)
{
	uint32_t f = RADIANT_ACT_FB_PARAMETERS | RADIANT_ACT_FB_HISTORY |
		     RADIANT_ACT_DROPPER_FB_LATCHED |
		     RADIANT_ACT_DROPPER_FB_MOMENTARY |
		     RADIANT_ACT_DROPPER_FB_TIMED |
		     RADIANT_ACT_DROPPER_FB_CONDITIONAL;

	if (dc->position_sensing) {
		f |= RADIANT_ACT_FB_POSITION_SENSING |
		     RADIANT_ACT_DROPPER_FB_TARGETED;
	}
	if (dc->post_type == RADIANT_ACT_DROPPER_POWERED) {
		f |= RADIANT_ACT_FB_POWERED;
	}
	cfg->kind = RADIANT_ACT_KIND_DROPPER;
	cfg->modes = (1u << ST(MODE_MANUAL)) | (1u << ST(MODE_TRANSPORT)) |
		     (1u << ST(MODE_SERVICE));
	cfg->has_lock = true;
	cfg->moving = true;
	cfg->motion_ops_00 = (uint16_t)(1u << OP(KEEP_ALIVE));
	cfg->motion_ops_20 = (uint16_t)((1u << (OP(HOLD) - 0x20u)) |
					(1u << (OP(SET_POSITION) - 0x20u)) |
					(1u << (OP(MOVE_TO) - 0x20u)));
	cfg->kind_ops = 1u;   /* RELEASE */
	cfg->features = f;
	cfg->latency_radiant = ST(LATENCY_B);
	cfg->latency_ble = ST(LATENCY_C);
}

/* ── The release in progress ────────────────────────────────────────────── */

struct radiant_act_proc *radiant_act_dropper_release_proc(
	struct radiant_act_core *c)
{
	struct radiant_act_dropper *d = post_of(c);
	struct radiant_act_proc *p;

	if (d->rp == RADIANT_ACT_NO_PROC) {
		return NULL;
	}
	p = radiant_act_proc_at(c, d->rp);
	if (p == NULL || !p->used || p->serial != d->rp_serial) {
		/* the pool reused it: the release is gone with it */
		d->rp = RADIANT_ACT_NO_PROC;
		return NULL;
	}
	return p;
}

/* Dropper.kind_proc_referenced: the release in progress is the kind's,
 * so the pool never takes it while the post is released (the stamp check
 * above stays, for a pool that had nothing else left). */
static bool hook_proc_referenced(const struct radiant_act_core *c, uint8_t index)
{
	const struct radiant_act_dropper *d = c->kind_state;

	return d != NULL && d->rp != RADIANT_ACT_NO_PROC && d->rp == index &&
	       c->procs[index].used && c->procs[index].serial == d->rp_serial;
}

static bool is_release(struct radiant_act_core *c,
		       const struct radiant_act_proc *p)
{
	return p != NULL && radiant_act_dropper_release_proc(c) == p;
}

static uint8_t completion_basis(const struct radiant_act_dropper *d)
{
	return d->cfg.position_sensing ? ST(BASIS_MEASURED) : ST(BASIS_ASSUMED);
}

static void log_release_ended(struct radiant_act_core *c, uint8_t slot,
			      uint8_t cause, uint16_t duration)
{
	uint8_t ev[4] = { slot, cause, (uint8_t)(duration & 0xFFu),
			  (uint8_t)(duration >> 8) };

	(void)radiant_act_log_event(c, RADIANT_ACT_DROPPER_EV_RELEASE_ENDED, ev,
				    sizeof(ev));
}

/* Dropper._end_release: event 16 with the cause and the duration (the
 * slot that ended it, or the release's own), and the release completes. */
static void end_release(struct radiant_act_core *c, uint8_t cause, int slot)
{
	struct radiant_act_dropper *d = post_of(c);
	struct radiant_act_proc *p = radiant_act_dropper_release_proc(c);
	int64_t duration;

	if (p == NULL) {
		return;
	}
	duration = (c->now - d->r_start) / 100;
	d->release = RADIANT_ACT_DROPPER_HOLDING;
	d->rp = RADIANT_ACT_NO_PROC;
	d->has_target = false;
	log_release_ended(c, slot < 0 ? p->slot : (uint8_t)slot, cause,
			  duration > 0xFFFF ? 0xFFFFu : (uint16_t)duration);
	if (radiant_act_motion(c) == p) {
		c->motion = RADIANT_ACT_NO_PROC;
	}
	if (!radiant_act_proc_terminal(p)) {
		/* OWNER-PENDING: terminal group reason and basis: however a
		 * release ends (a HOLD, the timer, keep-alives or the link
		 * lost, the maximum release time), its procedure completes with
		 * reason 0 and the position basis (measured with sensing, else
		 * assumed); the cause is carried by event 16 only (the model). */
		radiant_act_set(c, p, ST(COMPLETED), completion_basis(d), -1, -1);
	}
	radiant_act_state_page_changed(c);
}

/* The post is sent from where it is, or is going, to `target` (-1: wherever
 * the weight or the spring takes it): not to its fallback, extended, so it is
 * no longer *at fallback* (actuator 9). */
static void sent_to(struct radiant_act_core *c, int32_t target)
{
	struct radiant_act_dropper *d = post_of(c);
	double before = d->has_target ? (double)d->target : d->position;

	if (target != 100 &&
	    (target < 0 || fabs_(before - (double)target) >= 0.5) &&
	    radiant_act_left_fallback(c)) {
		radiant_act_state_page_changed(c);
	}
}

/* Dropper._release: a release of kind `rk` (0-4) with its argument. */
static void release(struct radiant_act_core *c, struct radiant_act_proc *p,
		    uint8_t rk, uint16_t arg)
{
	struct radiant_act_dropper *d = post_of(c);
	struct radiant_act_proc *old;
	struct radiant_act_proc *m;

	if (radiant_act_motion_gate(c, p, false, true, false)) {
		return;
	}
	m = radiant_act_motion(c);
	if (powered(d) && m != NULL && !radiant_act_proc_terminal(m) &&
	    !is_release(c, m) && radiant_act_fallback_finishes(c)) {
		/* it would end the motor's move to the fallback part way (9) */
		radiant_act_set(c, p, ST(BLOCKED), R(BATTERY), -1, -1);
		return;
	}
	/* a target or an end needs the position (24.2) */
	if (!d->known && (rk == REL(TARGETED) ||
			  (rk == REL(CONDITIONAL) &&
			   (arg & 0xFFu) != RADIANT_ACT_DROPPER_COND_SETTLED))) {
		radiant_act_set(c, p, ST(BLOCKED), R(MEASUREMENT_STALE), -1, -1);
		return;
	}
	sent_to(c, rk == REL(TARGETED) ? (int32_t)(arg & 0xFFu)
		   : rk == REL(CONDITIONAL) &&
				   (arg & 0xFFu) == RADIANT_ACT_DROPPER_COND_EXTENDED
			   ? 100
			   : -1);
	d->r_kind = rk;
	/* a release supersedes a move: its target goes with it */
	d->has_target = false;
	if (rk == REL(TIMED)) {
		int64_t tenths = arg != 0xFFFFu
					 ? (int64_t)arg
					 : param_or(c, RADIANT_ACT_DROPPER_P_TIMED, 20);

		d->r_until = (double)c->now + 100.0 * (double)tenths;
	} else if (rk == REL(TARGETED)) {
		d->r_target = (uint8_t)(arg & 0xFFu);
		d->r_above = d->position > (double)d->r_target;
		d->has_target = true;
		d->target = d->r_target;
	} else if (rk == REL(CONDITIONAL)) {
		d->r_condition = (uint8_t)(arg & 0xFFu);
	}
	d->r_keepalive = c->now;
	d->r_start = c->now;
	old = radiant_act_dropper_release_proc(c);
	if (old != NULL && !radiant_act_proc_terminal(old)) {
		radiant_act_set(c, old, ST(SUPERSEDED), R(NONE), -1, -1);
	}
	if (m != NULL && m != old && !radiant_act_proc_terminal(m)) {
		radiant_act_set(c, m, ST(SUPERSEDED), R(NONE), -1, -1);
	}
	if (d->release == RADIANT_ACT_DROPPER_HOLDING) {
		d->release_count++;
	}
	d->release = (uint8_t)(rk + 1u);
	d->rp = radiant_act_proc_index(c, p);
	d->rp_serial = p->serial;
	radiant_act_supersede_motion(c, p);
	d->has_settled = true;
	d->settled_since = c->now;
	radiant_act_set(c, p, ST(EXECUTING), R(NONE), 0xFD,
			rk == REL(TIMED)
				? remaining_s(d->r_until - (double)c->now)
				: 0xFF);
}

/* A powered move's own scratch (p->data) for a STOP (owner ruling
 * 2026-12-19, actuator 9): where it began + 1 (0 not known), where a STOP's
 * own move goes after it + 1 (0 nowhere), and whether it is a STOP's own. */
#define D_FROM   0
#define D_THEN   1
#define D_RETURN 2

/* Dropper._from: where a powered move begins, for a STOP's return: the
 * start of the move it supersedes, else the position now. */
static int32_t from_of(struct radiant_act_core *c,
		       const struct radiant_act_proc *p)
{
	const struct radiant_act_proc *old = radiant_act_motion(c);

	if (old != NULL && old != p && !radiant_act_proc_terminal(old) &&
	    old->data[D_FROM] != 0) {
		return old->data[D_FROM] - 1;
	}
	return round_pct(post_of(c)->position);
}

/* Dropper._move: a powered post moves to `target`. */
static void move(struct radiant_act_core *c, struct radiant_act_proc *p,
		 uint8_t target)
{
	struct radiant_act_dropper *d = post_of(c);
	int32_t start;

	/* 9: a move to the safe state (extended) is obeyed on a fault or a
	 * low battery */
	if (radiant_act_motion_gate(c, p, true, target == 100u, false)) {
		return;
	}
	if (!d->known) {
		radiant_act_set(c, p, ST(BLOCKED), R(MEASUREMENT_STALE), -1, -1);
		return;
	}
	sent_to(c, target);
	if (radiant_act_dropper_release_proc(c) != NULL) {
		end_release(c, END(COMMAND), p->slot);
	}
	start = from_of(c, p);
	radiant_act_supersede_motion(c, p);
	d->has_target = true;
	d->target = target;
	if (fabs_(d->position - (double)target) < 0.5) {
		d->has_target = false;
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return;
	}
	p->data[D_FROM] = start + 1;
	radiant_act_set(c, p, ST(EXECUTING), R(NONE), 0,
			remaining_s(fabs_(d->position - (double)target) /
				    d->cfg.rate_pct_ms));
}

static void set_position(struct radiant_act_core *c, struct radiant_act_proc *p,
			 uint8_t semantic)
{
	if (powered(post_of(c))) {
		move(c, p, semantic == 0u ? 0u : 100u);
		return;
	}
	release(c, p, REL(CONDITIONAL),
		semantic == 0u ? RADIANT_ACT_DROPPER_COND_LOWERED
			       : RADIANT_ACT_DROPPER_COND_EXTENDED);
}

static void move_to(struct radiant_act_core *c, struct radiant_act_proc *p,
		    uint8_t target)
{
	if (powered(post_of(c))) {
		move(c, p, target);
		return;
	}
	release(c, p, REL(TARGETED), target);
}

static uint8_t release_kind(struct radiant_act_core *c,
			    const struct radiant_act_proc *p)
{
	uint8_t rk = (uint8_t)p->f.p[0];

	if (rk == REL(DEFAULT)) {
		rk = (uint8_t)param_or(c, RADIANT_ACT_DROPPER_P_DEFAULT_RELEASE,
				       REL(LATCHED));
	}
	return rk;
}

/* Dropper.op_keep_alive: renews the momentary release of the same slot
 * and procedure number; otherwise completed, already. */
static void keep_alive(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_dropper *d = post_of(c);
	struct radiant_act_proc *rp = radiant_act_dropper_release_proc(c);

	if (rp == NULL || rp->number != (uint16_t)p->f.p[0] ||
	    rp->slot != p->slot) {
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return;
	}
	d->r_keepalive = c->now;
	radiant_act_done(c, p, ST(BASIS_MEASURED));
}

/* Dropper.op_hold: ends a release where the post is, or a powered
 * motion; a fallback under a critical battery finishes, as with a STOP. */
static void hold(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_dropper *d = post_of(c);
	struct radiant_act_proc *m = radiant_act_motion(c);

	if (radiant_act_dropper_release_proc(c) != NULL) {
		end_release(c, END(COMMAND), p->slot);
	} else if (m != NULL && !radiant_act_proc_terminal(m)) {
		if (radiant_act_fallback_finishes(c)) {
			radiant_act_stop_cmd(c, p);
			return;
		}
		d->has_target = false;
		radiant_act_set(c, m, ST(CANCELLED), R(NONE), -1, -1);
	} else {
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return;
	}
	if (radiant_act_left_fallback(c)) {
		radiant_act_state_page_changed(c); /* ended part way (9) */
	}
	radiant_act_done(c, p, ST(BASIS_MEASURED));
}

static bool handle(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	switch (p->opcode) {
	case RADIANT_ACT_DROPPER_OP_RELEASE:
		release(c, p, release_kind(c, p), (uint16_t)p->f.p[1]);
		return true;
	case OP(KEEP_ALIVE):
		keep_alive(c, p);
		return true;
	case OP(HOLD):
		hold(c, p);
		return true;
	case OP(SET_POSITION):
		set_position(c, p, (uint8_t)p->f.p[0]);
		return true;
	case OP(MOVE_TO):
		move_to(c, p, (uint8_t)p->f.p[0]);
		return true;
	default:
		return false;
	}
}

static bool validate(struct radiant_act_core *c, struct radiant_act_proc *p,
		     uint8_t *state, uint8_t *reason)
{
	struct radiant_act_dropper *d = post_of(c);

	*state = ST(REJECTED);
	if (p->opcode == RADIANT_ACT_DROPPER_OP_RELEASE) {
		uint8_t rk = release_kind(c, p);
		uint8_t arg = (uint8_t)(p->f.p[1] & 0xFF);

		if (rk > REL(CONDITIONAL)) {
			/* a reserved enumeration value (15.3, triage
			 * 2026-12-19): *invalid parameter* (29) */
			*reason = R(INVALID_PARAMETER);
			return true;
		}
		if (rk == REL(TARGETED)) {
			if (!d->cfg.position_sensing) {
				*reason = R(NOT_SUPPORTED);
				return true;
			}
			if (arg > 100u) {
				*reason = R(OUT_OF_RANGE);
				return true;
			}
		}
		if (rk == REL(CONDITIONAL) && arg > RADIANT_ACT_DROPPER_COND_LOWERED) {
			*reason = R(NOT_SUPPORTED);
			return true;
		}
		/* 24.3: a targeted or conditional argument is byte 1; byte 2
		 * is 0xFF */
		if ((rk == REL(TARGETED) || rk == REL(CONDITIONAL)) &&
		    (p->f.p[1] >> 8) != 0xFF) {
			*reason = R(INVALID_PARAMETER);
			return true;
		}
	}
	if (p->opcode == OP(SET_POSITION) && p->f.p[0] != 0 && p->f.p[0] != 1) {
		/* the model's: lowered and extended only, no preset heights */
		*reason = R(NOT_SUPPORTED);
		return true;
	}
	if (p->opcode == OP(MOVE_TO)) {
		if (!powered(d) && !d->cfg.position_sensing) {
			*reason = R(NOT_SUPPORTED);
			return true;
		}
		if (p->f.p[0] > 100) {
			*reason = R(OUT_OF_RANGE);
			return true;
		}
	}
	return false;
}

/* An input's action: go to (lowered or extended). Step, toggle, trim and
 * presets are not the post's. */
static bool action(struct radiant_act_core *c, struct radiant_act_proc *p,
		   uint8_t act, int32_t value)
{
	if (act != RADIANT_ACT_A_GOTO) {
		return false;
	}
	if (value != 0 && value != 1) {
		radiant_act_set(c, p, ST(REJECTED), R(NOT_SUPPORTED), -1, -1);
		return true;
	}
	set_position(c, p, (uint8_t)value);
	return true;
}

static bool start_momentary(struct radiant_act_core *c,
			    struct radiant_act_proc *p)
{
	release(c, p, REL(MOMENTARY), 0xFFFFu);
	return true;
}

static void keep_momentary(struct radiant_act_core *c,
			   struct radiant_act_proc *p)
{
	if (is_release(c, p)) {
		post_of(c)->r_keepalive = c->now;
	}
}

static void end_momentary(struct radiant_act_core *c, struct radiant_act_proc *p,
			  uint8_t cause)
{
	if (is_release(c, p)) {
		end_release(c, cause, -1);
	}
}

/* Dropper.stop_motion (STOP, CANCEL): a release ends, cause 0 with its
 * duration (24.4); the core cancels the procedure. */
static void stop_motion(struct radiant_act_core *c)
{
	struct radiant_act_dropper *d = post_of(c);
	struct radiant_act_proc *rp = radiant_act_dropper_release_proc(c);

	if (rp != NULL && rp == radiant_act_motion(c)) {
		int64_t duration = (c->now - d->r_start) / 100;

		d->rp = RADIANT_ACT_NO_PROC;
		d->release = RADIANT_ACT_DROPPER_HOLDING;
		log_release_ended(c, rp->slot, END(COMMAND),
				  duration > 0xFFFF ? 0xFFFFu
						    : (uint16_t)duration);
	}
	d->has_target = false;
}

/* Dropper.motion_survives: the common rule (12.12, 9). A release is no
 * powered motion and goes to the safe state, so a fault or a low battery
 * leaves it; a powered move to extended (the safe state) goes on too. The
 * lock ends both, but not a powered fallback under a critical battery (owner
 * ruling 2026-12-27). Default for the least damage (owner ruling 2026-12-19):
 * any other powered move stops, since a post held where it is cannot hurt
 * and a drive pushed on through a fault can. A low battery is a warning
 * (owner ruling 44): the rider's move goes on, and stops when the battery
 * becomes critical; the post's own moves keep the rule above. */
static bool motion_survives(struct radiant_act_core *c,
			    const struct radiant_act_proc *p, uint8_t reason)
{
	const struct radiant_act_dropper *d = post_of(c);

	if (reason == R(LOCKED)) {
		return !is_release(c, p) && radiant_act_fallback_finishes(c);
	}
	if (is_release(c, p)) {
		return true;
	}
	if (reason == R(BATTERY) && p->slot != RADIANT_ACT_COMPONENT &&
	    radiant_act_battery_warns(c)) {
		return true;
	}
	return d->has_target && d->target == 100u;
}

static void on_link_lost(struct radiant_act_core *c, uint8_t slot)
{
	struct radiant_act_proc *rp = radiant_act_dropper_release_proc(c);

	if (rp != NULL && rp->slot == slot &&
	    post_of(c)->r_kind == REL(MOMENTARY)) {
		end_release(c, END(LINK_LOST), -1);
	}
}

static bool default_action(struct radiant_act_core *c, uint8_t slot,
			   uint8_t control, uint8_t function, uint8_t *act,
			   uint8_t *value)
{
	(void)c;
	(void)slot;
	(void)control;
	switch (function) {
	case RADIANT_ACT_FN_PRIMARY:
		*act = RADIANT_ACT_A_MOMENTARY;
		*value = 0xFF;
		return true;
	case RADIANT_ACT_FN_INCREASE:
		*act = RADIANT_ACT_A_STEP;
		*value = 1;
		return true;
	case RADIANT_ACT_FN_DECREASE:
		*act = RADIANT_ACT_A_STEP;
		*value = 0xFF;
		return true;
	default:
		return false;
	}
}

/* A procedure of the post's own (its fallback): slot COMPONENT, number 0,
 * reported. */
static struct radiant_act_proc *own_proc(struct radiant_act_core *c,
					 uint8_t opcode)
{
	struct radiant_act_proc *p = radiant_act_proc_new(c);

	p->slot = RADIANT_ACT_COMPONENT;
	p->opcode = opcode;
	p->f.opcode = opcode;
	p->cls = CLS(MOTION);
	p->transport = RADIANT_ACT_TRANSPORT_RADIANT;
	p->arrived = c->now;
	p->reported = true;
	return p;
}

/* Dropper.fallback: safe position after T is extended. A powered post
 * moves up; a passive post holding is released until fully extended. */
static void fallback(struct radiant_act_core *c)
{
	struct radiant_act_dropper *d = post_of(c);
	struct radiant_act_proc *p;

	if (powered(d)) {
		p = own_proc(c, OP(SET_POSITION));
		p->f.p[0] = 1;
		p->f.present = 1u;
		move(c, p, 100);
	} else if (d->release == RADIANT_ACT_DROPPER_HOLDING) {
		/* a passive post released at T stays released (owner ruling
		 * 2026-12-19: communication loss holds a state the post is fine
		 * in long term); only a holding post is released to extend */
		p = own_proc(c, RADIANT_ACT_DROPPER_OP_RELEASE);
		release(c, p, REL(CONDITIONAL), RADIANT_ACT_DROPPER_COND_EXTENDED);
	}
}

/* Dropper._own_move: a STOP's own powered move (slot COMPONENT) to
 * `target`, then (`then` >= 0) back to `then`. No gate: the move it replaces
 * passed it, and the gate's own rule ends a motion it closes on. `origin`
 * (>= 0) is where the move it replaces began, the last settled height: a
 * return is no settling, so a move that supersedes it, and a STOP of that,
 * still go back there (actuator 9, review d55671e7 08). */
static void own_move(struct radiant_act_core *c, uint8_t target, int32_t then,
		     int32_t origin)
{
	struct radiant_act_dropper *d = post_of(c);
	struct radiant_act_proc *p;

	if (fabs_(d->position - (double)target) < 0.5) {
		if (then >= 0) {
			own_move(c, (uint8_t)then, -1, origin);
		}
		return;
	}
	p = own_proc(c, OP(MOVE_TO));
	p->rank = RADIANT_ACT_RANK_CONTROLLER;
	p->f.p[0] = target;
	p->f.present = 1u;
	radiant_act_supersede_motion(c, p);
	d->has_target = true;
	d->target = target;
	p->data[D_FROM] = (origin >= 0 ? origin : round_pct(d->position)) + 1;
	p->data[D_THEN] = then + 1;
	p->data[D_RETURN] = 1;
	radiant_act_set(c, p, ST(EXECUTING), R(NONE), 0,
			remaining_s(fabs_(d->position - (double)target) /
				    d->cfg.rate_pct_ms));
}

/* Dropper.stop_default (owner ruling 2026-12-19, actuator 9): a release
 * ends where the post is, as letting go of a lever does (the core's stop).
 * A powered move stays where it got to: every height is a rideable height,
 * and a post that moved again after a STOP would surprise the rider (owner
 * ruling 24, 2026-12-19: KEEP; a maker may override it, as with every
 * kind). A STOP's own move finishes, but not in teach (16.6). */
static uint8_t stop_default(struct radiant_act_core *c,
			    const struct radiant_act_proc *p)
{
	return p->data[D_RETURN] != 0 && !c->teach ? RADIANT_ACT_STOP_FINISH
						   : RADIANT_ACT_STOP_KEEP;
}

static bool stop_as(struct radiant_act_core *c, struct radiant_act_proc *p,
		    uint8_t policy)
{
	struct radiant_act_dropper *d = post_of(c);
	int32_t start = p->data[D_FROM] - 1;
	int32_t target = d->has_target ? d->target : -1;

	if (is_release(c, p) || !powered(d) ||
	    policy == RADIANT_ACT_STOP_KEEP) {
		return false;
	}
	if (policy == RADIANT_ACT_STOP_FINISH) {
		return true;
	}
	stop_motion(c);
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

/* A gesture holds the momentary release (a *held* input keeps it). */
static bool gesture_holds(const struct radiant_act_core *c, uint8_t rp)
{
	for (uint8_t i = 0; i < RADIANT_ACT_GESTURES; i++) {
		if (c->gestures[i].used && c->gestures[i].momentary == rp) {
			return true;
		}
	}
	return false;
}

/* The post has not moved for the settle time (parameter 19). */
static bool condition_met_settled(struct radiant_act_core *c,
				  const struct radiant_act_dropper *d)
{
	double settle = 10.0 * (double)param_or(c, RADIANT_ACT_DROPPER_P_SETTLE,
						 30);

	return d->has_settled && (double)(c->now - d->settled_since) >= settle;
}

static bool condition_met(struct radiant_act_core *c,
			  const struct radiant_act_dropper *d)
{
	switch (d->r_condition) {
	case RADIANT_ACT_DROPPER_COND_EXTENDED:
		return d->position >= 100.0;
	case RADIANT_ACT_DROPPER_COND_LOWERED:
		return d->position <= 0.0;
	default: {
		double settle = 10.0 * (double)param_or(
			c, RADIANT_ACT_DROPPER_P_SETTLE, 30);

		return d->has_settled &&
		       (double)(c->now - d->settled_since) >= settle;
	}
	}
}

static uint32_t keepalive_ms(const struct radiant_act_core *c)
{
	return c->kind->keepalive_ms != 0u ? c->kind->keepalive_ms : 100u;
}

/* Dropper.tick_kind: the released passive post moves under its force; a
 * release ends on its own terms; a powered post moves to its target. */
static void tick(struct radiant_act_core *c)
{
	struct radiant_act_dropper *d = post_of(c);
	int64_t dt = d->has_last_tick ? c->now - d->last_tick : 0;
	struct radiant_act_proc *rp;
	struct radiant_act_proc *m;

	d->has_last_tick = true;
	d->last_tick = c->now;
	rp = radiant_act_dropper_release_proc(c);
	if (rp != NULL && !powered(d) && d->force != 0 && dt > 0 && reckons(d)) {
		double before = d->position;
		double x = d->position +
			   (double)d->force * d->cfg.rate_pct_ms * (double)dt;

		d->position = x > 100.0 ? 100.0 : (x < 0.0 ? 0.0 : x);
		if (d->position != before) {
			d->has_settled = true;
			d->settled_since = c->now;
		}
	}
	if (rp != NULL) {
		switch (d->r_kind) {
		case REL(MOMENTARY):
			if (c->now - d->r_keepalive >=
				    (int64_t)RADIANT_ACT_GESTURE_INTERVALS *
					    keepalive_ms(c) &&
			    !gesture_holds(c, d->rp)) {
				end_release(c, END(KEEPALIVE), -1);
			}
			break;
		case REL(TIMED):
			if ((double)c->now >= d->r_until) {
				end_release(c, END(TIMER), -1);
			}
			break;
		case REL(TARGETED):
			if ((d->position <= (double)d->r_target) == d->r_above ||
			    fabs_(d->position - (double)d->r_target) < 0.5) {
				end_release(c, END(TARGET), -1);
			} else if (((d->force > 0 && d->position >= 100.0) ||
				    (d->force < 0 && d->position <= 0.0)) &&
				   condition_met_settled(c, d)) {
				/* the post has settled at the end the force
				 * holds it against, away from the target: the
				 * release ends there (it never would), cause 5
				 * *condition met*: the post settled (triage
				 * 2026-12-19). */
				end_release(c, END(CONDITION), -1);
			}
			break;
		case REL(CONDITIONAL):
			if (condition_met(c, d)) {
				end_release(c, END(CONDITION), -1);
			}
			break;
		case REL(LATCHED): {
			/* OWNER-PENDING: maximum release time: only a latched
			 * release ends at parameter 18 (the model); 24.4 does
			 * not say which kinds it bounds (a long timed release,
			 * a momentary one kept alive, a target never reached). */
			int64_t max = param_or(c, RADIANT_ACT_DROPPER_P_MAX_RELEASE, 0);

			if (max != 0 && (double)(c->now - d->r_start) >=
						100.0 * (double)max) {
				end_release(c, END(MAX_TIME), -1);
			}
			break;
		}
		default:
			break;
		}
	}
	m = radiant_act_motion(c);
	if (powered(d) && m != NULL && m->state == ST(EXECUTING) &&
	    d->has_target) {
		/* a real sensing post arrives on a reading */
		double step = reckons(d) ? d->cfg.rate_pct_ms * (double)dt : 0.5;

		if (fabs_((double)d->target - d->position) <= step ||
		    (!reckons(d) &&
		     fabs_((double)d->target - d->position) < 0.5)) {
			d->position = (double)d->target;
			d->has_target = false;
			radiant_act_set(c, m, ST(COMPLETED), completion_basis(d), -1,
					-1);
			if (m->data[D_THEN] != 0) {
				own_move(c, (uint8_t)(m->data[D_THEN] - 1), -1,
					 m->data[D_FROM] - 1);
			}
		} else if (!reckons(d)) {
			/* the motor runs; the sensor reports */
		} else if ((double)d->target > d->position) {
			d->position += step;
		} else {
			d->position -= step;
		}
	}
}

void radiant_act_dropper_measure(struct radiant_act_core *c,
				 radiant_act_ms_t now, uint8_t pct)
{
	struct radiant_act_dropper *d = post_of(c);
	double v = pct > 100u ? 100.0 : (double)pct;

	if (now > c->now) {
		c->now = now;
	}
	if (!d->known || v != d->position) {
		d->has_settled = true;
		d->settled_since = c->now;
		radiant_act_state_page_changed(c);
	}
	d->position = v;
	d->known = true;
}

static void reset_counters(struct radiant_act_core *c, uint8_t group)
{
	(void)group;
	post_of(c)->release_count = 0;
}

/* Parameters 16 and 18 start at the post's declared values (the model sets
 * them after its base constructor). The first session runs inside
 * radiant_act_core_init(), after the core's parameter defaults and before
 * an app restores its stored ones. */
static void param_put(struct radiant_act_core *c, uint8_t pid, int64_t v)
{
	for (uint8_t i = 0; i < c->kind->nparams; i++) {
		if (c->kind->params[i].pid == pid) {
			/* the core's storage: common 1-10, then the kind's in
			 * the order of its table */
			c->params[10u + i] = v;
			c->params_set |= 1u << (10u + i);
			return;
		}
	}
}

static void on_new_session(struct radiant_act_core *c)
{
	struct radiant_act_dropper *d = post_of(c);

	if (d->defaults_applied) {
		return;
	}
	d->defaults_applied = true;
	param_put(c, RADIANT_ACT_DROPPER_P_DEFAULT_RELEASE,
		  d->cfg.default_release);
	param_put(c, RADIANT_ACT_DROPPER_P_MAX_RELEASE, d->cfg.max_release);
}

void radiant_act_dropper_set_force(struct radiant_act_core *c,
				   radiant_act_ms_t now, int8_t force)
{
	struct radiant_act_dropper *d = post_of(c);

	c->now = now;
	d->force = force;
	d->has_settled = true;
	d->settled_since = now;
}

/* ── Pages ──────────────────────────────────────────────────────────────── */

void radiant_act_dropper_page1_encode(const struct radiant_act_dropper_page1 *p,
				      uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_STATE;
	out[1] = (uint8_t)((p->seq & 0x0Fu) | (uint8_t)((p->mode & 0x0Fu) << 4));
	out[2] = p->position;
	out[3] = p->requested;
	out[4] = (uint8_t)((p->release & 7u) | (p->moving ? 0x08u : 0u) |
			   (p->fault ? 0x10u : 0u) | (p->override ? 0x20u : 0u) |
			   (p->request_present ? 0x40u : 0u) |
			   (p->locked ? 0x80u : 0u));
	out[5] = (uint8_t)((p->last_state & 0x0Fu) |
			   (uint8_t)((p->last_slot & 0x0Fu) << 4));
	out[6] = (uint8_t)((p->basis & 3u) | (p->at_fallback ? 0x04u : 0u));
	out[7] = 0xFF;
}

int radiant_act_dropper_page1_decode(const uint8_t in[8],
				     struct radiant_act_dropper_page1 *p)
{
	if (in[0] != RADIANT_ACT_PAGE_STATE) {
		return -EINVAL;
	}
	p->seq = in[1] & 0x0Fu;
	p->mode = in[1] >> 4;
	p->position = in[2];
	p->requested = in[3];
	p->release = in[4] & 7u;
	p->moving = (in[4] & 0x08u) != 0u;
	p->fault = (in[4] & 0x10u) != 0u;
	p->override = (in[4] & 0x20u) != 0u;
	p->request_present = (in[4] & 0x40u) != 0u;
	p->locked = (in[4] & 0x80u) != 0u;
	p->last_state = in[5] & 0x0Fu;
	p->last_slot = in[5] >> 4;
	p->basis = in[6] & 3u;
	p->at_fallback = (in[6] & 0x04u) != 0u;
	return 0;
}

void radiant_act_dropper_page1_now(struct radiant_act_core *c,
				   struct radiant_act_dropper_page1 *p)
{
	struct radiant_act_dropper *d = post_of(c);
	bool released = radiant_act_dropper_release_proc(c) != NULL;
	uint8_t state;
	uint8_t slot;

	radiant_act_last(c, &state, &slot);
	p->seq = c->seq;
	p->mode = c->mode;
	p->position = d->known && (d->cfg.position_sensing ||
				   d->release == RADIANT_ACT_DROPPER_HOLDING)
			      ? round_pct(d->position)
			      : 0xFFu;
	p->requested = d->has_target ? d->target : 0xFFu;
	p->release = d->release;
	p->moving = (released && d->force != 0 && d->position > 0.0 &&
		     d->position < 100.0) ||
		    (powered(d) && d->has_target);
	p->fault = radiant_act_fault_bit(c);
	p->override = radiant_act_override_active(c);
	/* page 1 "request present": a requested change is outstanding (owner
	 * ruling 2026-12-19): set while a target is, cleared at completion */
	p->request_present = d->has_target;
	p->locked = c->locked;
	p->last_state = state;
	p->last_slot = slot;
	if (!d->known) {
		p->basis = 3u; /* unknown (24.2) */
	} else if (d->cfg.position_sensing) {
		p->basis = ST(BASIS_MEASURED);
	} else {
		p->basis = d->release == RADIANT_ACT_DROPPER_HOLDING
				   ? ST(BASIS_ASSUMED)
				   : 3u; /* unknown */
	}
	p->at_fallback = c->at_fallback;
}

static void page1(struct radiant_act_core *c, uint8_t out[8])
{
	struct radiant_act_dropper_page1 p;

	radiant_act_dropper_page1_now(c, &p);
	radiant_act_dropper_page1_encode(&p, out);
}

void radiant_act_dropper_page2_encode(const struct radiant_act_dropper_page2 *p,
				      uint8_t out[8])
{
	out[0] = 2;
	out[1] = p->seq & 0x0Fu;
	radiant_act_put_le(&out[2], p->height, 2);
	radiant_act_put_le(&out[4], p->travel, 2);
	out[6] = p->release_count;
	out[7] = p->decision_reason;
}

int radiant_act_dropper_page2_decode(const uint8_t in[8],
				     struct radiant_act_dropper_page2 *p)
{
	if (in[0] != 2u) {
		return -EINVAL;
	}
	p->seq = in[1] & 0x0Fu;
	p->height = (uint16_t)radiant_act_get_le(&in[2], 2);
	p->travel = (uint16_t)radiant_act_get_le(&in[4], 2);
	p->release_count = in[6];
	p->decision_reason = in[7];
	return 0;
}

void radiant_act_dropper_page2_now(struct radiant_act_core *c,
				   struct radiant_act_dropper_page2 *p)
{
	struct radiant_act_dropper *d = post_of(c);

	p->seq = c->seq;
	p->height = !d->cfg.position_sensing ? 0xFFFDu
		    : !d->known		     ? 0xFFFFu
					     : (uint16_t)(int64_t)(d->position *
							   (double)d->cfg.travel /
							   100.0);
	p->travel = d->cfg.travel;
	p->release_count = d->release_count;
	p->decision_reason = c->decision_reason;
}

static bool kind_page(struct radiant_act_core *c, uint8_t page, uint8_t out[8])
{
	struct radiant_act_dropper_page2 p;

	if (page != 2u) {
		return false;
	}
	radiant_act_dropper_page2_now(c, &p);
	radiant_act_dropper_page2_encode(&p, out);
	return true;
}

static uint8_t rotation(struct radiant_act_core *c, uint32_t n)
{
	(void)c;
	return n % 8u == 4u ? 2u : 1u;
}

/* ── Seatpost Data ──────────────────────────────────────────────────────── */

int radiant_act_dropper_data_encode(const struct radiant_act_dropper_data *d,
				    uint8_t *out, size_t cap)
{
	if (d->flags != 0u || cap < RADIANT_ACT_DROPPER_DATA_LEN) {
		return -EINVAL;
	}
	out[0] = (uint8_t)(d->flags & 0xFFu);
	out[1] = (uint8_t)(d->flags >> 8);
	out[2] = d->mode;
	out[3] = d->position;
	out[4] = d->requested;
	out[5] = d->status;
	out[6] = d->last_procedure;
	out[7] = d->basis;
	radiant_act_put_le(&out[8], d->height, 2);
	radiant_act_put_le(&out[10], d->travel, 2);
	out[12] = d->release_count;
	out[13] = d->decision_reason;
	return RADIANT_ACT_DROPPER_DATA_LEN;
}

int radiant_act_dropper_data_decode(const uint8_t *in, size_t len,
				    struct radiant_act_dropper_data *d)
{
	if (len < RADIANT_ACT_DROPPER_DATA_LEN) {
		return -EINVAL;
	}
	memset(d, 0, sizeof(*d));
	d->flags = (uint16_t)(in[0] | (in[1] << 8));
	d->mode = in[2];
	d->position = in[3];
	d->requested = in[4];
	d->status = in[5];
	d->last_procedure = in[6];
	d->basis = in[7];
	d->height = (uint16_t)radiant_act_get_le(&in[8], 2);
	d->travel = (uint16_t)radiant_act_get_le(&in[10], 2);
	d->release_count = in[12];
	d->decision_reason = in[13];
	return 0;
}

int radiant_act_dropper_data(struct radiant_act_core *c, uint8_t *out,
			     size_t cap)
{
	uint8_t p1[8];
	struct radiant_act_dropper_page2 p2;
	struct radiant_act_dropper_data d;

	page1(c, p1);
	radiant_act_dropper_page2_now(c, &p2);
	d.flags = 0;
	d.mode = c->mode;
	d.position = p1[2];
	d.requested = p1[3];
	d.status = p1[4];
	d.last_procedure = p1[5];
	d.basis = p1[6];
	d.height = p2.height;
	d.travel = p2.travel;
	d.release_count = p2.release_count;
	d.decision_reason = c->decision_reason;
	return radiant_act_dropper_data_encode(&d, out, cap);
}

/* ── Declarations (24.1) ────────────────────────────────────────────────── */

void radiant_act_dropper_decl16_encode(uint8_t type, uint8_t default_release,
				       uint16_t travel, uint16_t max_release,
				       uint8_t out[8])
{
	uint8_t v[6];

	v[0] = type;
	v[1] = default_release;
	radiant_act_put_le(&v[2], travel, 2);
	radiant_act_put_le(&v[4], max_release, 2);
	radiant_act_p57_encode(RADIANT_ACT_DROPPER_DECL_POST, v, sizeof(v), out);
}

int radiant_act_dropper_decl16_decode(const uint8_t in[8], uint8_t *type,
				      uint8_t *default_release,
				      uint16_t *travel, uint16_t *max_release)
{
	if (in[0] != RADIANT_ACT_PAGE_DECLARATION ||
	    in[1] != RADIANT_ACT_DROPPER_DECL_POST) {
		return -EINVAL;
	}
	*type = in[2];
	*default_release = in[3];
	*travel = (uint16_t)radiant_act_get_le(&in[4], 2);
	*max_release = (uint16_t)radiant_act_get_le(&in[6], 2);
	return 0;
}

void radiant_act_dropper_decl17_encode(uint8_t wake_sources, uint8_t awake_10s,
				       uint8_t keepalive_10ms,
				       uint8_t max_waiting, uint8_t standby_5ms,
				       uint8_t out[8])
{
	uint8_t v[5] = { wake_sources, awake_10s, keepalive_10ms, max_waiting,
			 standby_5ms };

	radiant_act_p57_encode(RADIANT_ACT_DROPPER_DECL_WAKE, v, sizeof(v), out);
}

static bool declaration(struct radiant_act_core *c, uint8_t i, uint8_t out[8])
{
	struct radiant_act_dropper *d = post_of(c);

	switch (i) {
	case 0:
		radiant_act_dropper_decl16_encode(
			d->cfg.post_type,
			(uint8_t)param_or(c, RADIANT_ACT_DROPPER_P_DEFAULT_RELEASE,
					  0),
			d->cfg.travel,
			(uint16_t)param_or(c, RADIANT_ACT_DROPPER_P_MAX_RELEASE, 0),
			out);
		return true;
	case 1:
		/* wake by a lever, a command and motion; 30 min awake; 100 ms
		 * keep-alives; 250 ms standby beacons (the model's) */
		radiant_act_dropper_decl17_encode(0x13u, 180u, 10u, 0xFFu, 50u,
						  out);
		return true;
	default:
		return false;
	}
}

/* ── Control Point bodies ───────────────────────────────────────────────── */

const struct radiant_act_layout radiant_act_dropper_release_layout = {
	3, { { 1u, 0u }, { 2u, 0u },
	     { 1u, RADIANT_ACT_PF_OPTIONAL | RADIANT_ACT_PF_REASON } }
};

size_t radiant_act_dropper_release_body(uint8_t release_kind, uint16_t argument,
					uint8_t reason, uint8_t out[5])
{
	out[0] = RADIANT_ACT_DROPPER_OP_RELEASE;
	out[1] = release_kind;
	radiant_act_put_le(&out[2], argument, 2);
	if (reason == 0xFFu) {
		return 4;
	}
	out[4] = reason;
	return 5;
}

size_t radiant_act_dropper_set_position_body(uint8_t semantic, uint8_t reason,
					     uint8_t out[3])
{
	out[0] = OP(SET_POSITION);
	out[1] = semantic;
	if (reason == 0xFFu) {
		return 2;
	}
	out[2] = reason;
	return 3;
}

size_t radiant_act_dropper_hold_body(uint8_t reason, uint8_t out[2])
{
	out[0] = OP(HOLD);
	if (reason == 0xFFu) {
		return 1;
	}
	out[1] = reason;
	return 2;
}

/* ── The kind ───────────────────────────────────────────────────────────── */

#define PD_POST (RADIANT_ACT_PD_WRITABLE | RADIANT_ACT_PD_STATIONARY | \
		 RADIANT_ACT_PD_PERSISTS | RADIANT_ACT_PD_HAS_MIN | \
		 RADIANT_ACT_PD_HAS_MAX | RADIANT_ACT_PD_HAS_DEF)

static const struct radiant_act_param_def dropper_params[] = {
	{ RADIANT_ACT_DROPPER_P_DEFAULT_RELEASE, RADIANT_ACT_T_ENUM,
	  RADIANT_ACT_U_NONE, PD_POST, RADIANT_ACT_SETCLS_CONFIG, 0, 1, 0, 4, 0,
	  0, "default release", NULL },
	{ RADIANT_ACT_DROPPER_P_TIMED, RADIANT_ACT_T_U16, RADIANT_ACT_U_100MS,
	  PD_POST, RADIANT_ACT_SETCLS_CONFIG, 0, 2, 1, 600, 0, 20,
	  "timed release", NULL },
	{ RADIANT_ACT_DROPPER_P_MAX_RELEASE, RADIANT_ACT_T_U16,
	  RADIANT_ACT_U_100MS, PD_POST, RADIANT_ACT_SETCLS_CONFIG, 0, 2, 0,
	  0xFFFC, 0, 0, "max release time", NULL },
	{ RADIANT_ACT_DROPPER_P_SETTLE, RADIANT_ACT_T_U8, RADIANT_ACT_U_10MS,
	  PD_POST, RADIANT_ACT_SETCLS_CONFIG, 0, 1, 1, 250, 0, 30,
	  "settle time", NULL },
};

static const uint8_t dropper_teach[][2] = {
	{ RADIANT_ACT_A_MOMENTARY, 0xFF },  /* release */
};

const struct radiant_act_kind_ops radiant_act_dropper_ops = {
	.kind_op_class = { [0] = CLS(MOTION) },
	.kind_layouts = { [0] = &radiant_act_dropper_release_layout },
	.params = dropper_params,
	.nparams = 4,
	.teach_list = dropper_teach,
	.nteach = 1,
	.validate = validate,
	.handle = handle,
	.action = action,
	.start_momentary = start_momentary,
	.keep_momentary = keep_momentary,
	.end_momentary = end_momentary,
	.default_action = default_action,
	.stop_motion = stop_motion,
	.motion_survives = motion_survives,
	.stop_default = stop_default,
	.stop_as = stop_as,
	.fallback = fallback,
	.on_new_session = on_new_session,
	.on_link_lost = on_link_lost,
	.reset_counters = reset_counters,
	.tick = tick,
	.page1 = page1,
	.kind_page = kind_page,
	.rotation = rotation,
	.declaration = declaration,
	.proc_referenced = hook_proc_referenced,
};
