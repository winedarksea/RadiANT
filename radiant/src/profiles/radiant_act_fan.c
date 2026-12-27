/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_fan.c - the fan kind (docs/radiant-future-components.md
 * section 12) on radiant_act_core. See radiant_act_fan.h.
 *
 * Provenance: this project's own specification; the reference model is
 * tools/ant_component.py class Fan, followed rule for rule (its float speed
 * included, so the parity transcripts of tools/ec_kind_parity.py match byte
 * for byte). No ANT+ document was read for it.
 */
#include <errno.h>
#include <string.h>

#include <radiant/radiant_act_fan.h>

#define ST(x)  RADIANT_ACT_##x
#define R(x)   RADIANT_ACT_R_##x
#define OP(x)  RADIANT_ACT_OP_##x
#define CLS(x) RADIANT_ACT_CLS_##x

static struct radiant_act_fan *fan_of(struct radiant_act_core *c)
{
	return c->kind_state;
}

/* ── Numbers without libm ───────────────────────────────────────────────── */

static double fabs_(double x)
{
	return x < 0.0 ? -x : x;
}

/* Python's round() of a speed (0-100): half to even. */
static uint8_t round_speed(double x)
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

/* ── Rounding (12.3) ────────────────────────────────────────────────────── */

uint8_t radiant_act_fan_percent_to_step(uint8_t target, uint8_t steps)
{
	return (uint8_t)(((uint32_t)steps * target + 99u) / 100u);
}

uint8_t radiant_act_fan_round_up(uint8_t target, uint8_t steps, uint8_t lowest)
{
	if (target == 0u) {
		return 0;
	}
	if (steps != 0u) {
		uint32_t step = radiant_act_fan_percent_to_step(target, steps);

		return (uint8_t)(step * 100u / steps);
	}
	if (lowest != RADIANT_ACT_FAN_LOWEST_STEPPED && target < lowest) {
		return lowest;
	}
	return target;
}

uint8_t radiant_act_fan_accepted(const struct radiant_act_fan *f,
				 uint8_t target)
{
	return radiant_act_fan_round_up(target, f->cfg.steps,
					f->cfg.steps != 0u
						? RADIANT_ACT_FAN_LOWEST_STEPPED
						: f->cfg.lowest);
}

/* ── Configuration ──────────────────────────────────────────────────────── */

void radiant_act_fan_config_defaults(struct radiant_act_fan_config *fc)
{
	memset(fc, 0, sizeof(*fc));
	fc->steps = 0;
	fc->lowest = 20;
	fc->spin_up_ms = 3000;
	fc->spin_down_ms = 5000;
	fc->feedback = RADIANT_ACT_FAN_FEEDBACK_NONE;
	fc->oscillation = true;
}

void radiant_act_fan_init(struct radiant_act_fan *f,
			  const struct radiant_act_fan_config *fc)
{
	memset(f, 0, sizeof(*f));
	f->cfg = *fc;
	if (f->cfg.steps != 0u) {
		f->cfg.lowest = RADIANT_ACT_FAN_LOWEST_STEPPED;
	}
	if (f->cfg.spin_up_ms == 0u) {
		f->cfg.spin_up_ms = 1;
	}
	if (f->cfg.spin_down_ms == 0u) {
		f->cfg.spin_down_ms = 1;
	}
	f->last_on = 50;
}

void radiant_act_fan_configure(const struct radiant_act_fan_config *fc,
			       struct radiant_act_config *cfg)
{
	cfg->kind = RADIANT_ACT_KIND_FAN;
	cfg->modes = (1u << ST(MODE_MANUAL)) | (1u << ST(MODE_AUTOMATIC)) |
		     (1u << ST(MODE_SERVICE));
	cfg->moving = true;
	cfg->motion_ops_20 = (uint16_t)((1u << (OP(MOVE_TO) - 0x20u)) |
					(1u << (OP(STEP) - 0x20u)));
	cfg->kind_ops = fc->oscillation ? 1u : 0u;
	cfg->features = RADIANT_ACT_FB_PARAMETERS | RADIANT_ACT_FB_HISTORY |
			RADIANT_ACT_FB_AUTOMATIC | RADIANT_ACT_FAN_FB_STEPS |
			(fc->oscillation ? RADIANT_ACT_FAN_FB_OSCILLATION : 0u);
	/* 12.6: always stationary, no operation waits for a confirmation */
	cfg->activity_gated = false;
	cfg->latency_radiant = ST(LATENCY_D);
	cfg->latency_ble = ST(LATENCY_C);
	cfg->has_battery = false;
	cfg->observer_period = RADIANT_ACT_FAN_PERIOD;
	cfg->override_timeout_s = RADIANT_ACT_FAN_OVERRIDE_S;
}

/* ── Motion ─────────────────────────────────────────────────────────────── */

static uint8_t completion_basis(const struct radiant_act_fan *f)
{
	if (f->tacho_failed) {
		return ST(BASIS_ASSUMED);
	}
	if (f->cfg.feedback == RADIANT_ACT_FAN_FEEDBACK_MEASURED) {
		return ST(BASIS_MEASURED);
	}
	if (f->cfg.feedback == RADIANT_ACT_FAN_FEEDBACK_ESTIMATED) {
		return ST(BASIS_ESTIMATED);
	}
	return ST(BASIS_ASSUMED);
}

static double spin_ms(const struct radiant_act_fan *f, uint8_t target)
{
	double rate = (double)target > f->speed ? f->cfg.spin_up_ms
						: f->cfg.spin_down_ms;

	return fabs_((double)target - f->speed) / 100.0 * rate;
}

/* Fan._go: the battery guard (an increase below the critical threshold:
 * a low battery is a warning, owner ruling 44), the motion guards, then the
 * new requested speed. */
static void go(struct radiant_act_core *c, struct radiant_act_proc *p,
	       uint8_t target)
{
	struct radiant_act_fan *f = fan_of(c);

	if (radiant_act_battery_critical(c) && target > f->requested) {
		radiant_act_set(c, p, ST(BLOCKED), R(BATTERY), -1, -1);
		return;
	}
	if (radiant_act_motion_gate(c, p, false, (double)target <= f->speed,
				    false)) {
		return;
	}
	radiant_act_supersede_motion(c, p);
	f->requested = target;
	if (fabs_(f->speed - (double)target) < 0.5) {
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return;
	}
	radiant_act_set(c, p, ST(EXECUTING), R(NONE), 0,
			remaining_s(spin_ms(f, target)));
}

/* Fan.op_stop: speed 0, always obeyed after authentication and role. */
static void stop(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_fan *f = fan_of(c);

	radiant_act_supersede_motion(c, p);
	c->stop_ended = f->requested != 0u;
	f->requested = 0;
	if (f->speed == 0.0) {
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return;
	}
	radiant_act_set(c, p, ST(EXECUTING), R(NONE), 0,
			remaining_s(spin_ms(f, 0)));
}

uint8_t radiant_act_fan_accepted_below(const struct radiant_act_fan *f,
				       double speed)
{
	int32_t whole = (int32_t)(speed + 1e-9);

	if (f->cfg.steps != 0u) {
		for (int32_t s = f->cfg.steps; s > 0; s--) {
			if (s * 100 / f->cfg.steps <= whole) {
				return (uint8_t)(s * 100 / f->cfg.steps);
			}
		}
		return 0;
	}
	return whole >= f->cfg.lowest ? (uint8_t)whole : 0u;
}

/* Fan.op_cancel: the speed reached becomes the requested speed, the
 * accepted value at or below it, completed with the fan's own basis. A fan
 * on its way to 0 goes on: no CANCEL undoes a STOP.
 * OWNER-PENDING: CANCEL basis and step (the fan CANCEL item; the
 * coordinator's recommendation, 2026-12-19). */
static void cancel(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_fan *f = fan_of(c);
	struct radiant_act_proc *m = radiant_act_motion(c);

	if (f->requested != 0u) {
		if (m != NULL && !radiant_act_proc_terminal(m)) {
			radiant_act_set(c, m, ST(CANCELLED), R(NONE), -1, -1);
		}
		f->requested = radiant_act_fan_accepted_below(f, f->speed);
	}
	radiant_act_done(c, p, completion_basis(f));
}

/* Fan.stop_motion: the common rule ended the motion (lock, fault, battery):
 * the speed reached becomes the requested speed, as CANCEL. */
static void stop_motion(struct radiant_act_core *c)
{
	struct radiant_act_fan *f = fan_of(c);

	f->requested = radiant_act_fan_accepted_below(f, f->speed);
}

/* Fan.motion_survives: a fault or a low battery refuses increases only
 * (12.6); a decrease goes on. Default for the least damage (owner ruling
 * 2026-12-19): slowing a faulty or starved motor is safe, speeding it up is
 * not; the lock stops either. A low battery is a warning (owner ruling 44):
 * the rider's increase goes on, and stops when the battery becomes
 * critical; the automation's, refused at low, stops at low. */
static bool motion_survives(struct radiant_act_core *c,
			    const struct radiant_act_proc *p, uint8_t reason)
{
	const struct radiant_act_fan *f = fan_of(c);

	if (reason == R(BATTERY) && p->slot != RADIANT_ACT_COMPONENT &&
	    radiant_act_battery_warns(c)) {
		return true;
	}
	return (reason == R(FAULT) || reason == R(BATTERY)) &&
	       (double)f->requested <= f->speed;
}

/* Fan._on_power_loss: RAM is gone and an unpowered fan stops (12.13). */
static void on_power_loss(struct radiant_act_core *c)
{
	struct radiant_act_fan *f = fan_of(c);

	f->speed = 0.0;
	f->requested = 0;
	f->oscillating = false;
	f->last_on = 50;
}

/* Fan.do_step: no wrap; up from 0 to the lowest running speed, down from
 * the lowest to 0. The base is the requested speed. */
static void step(struct radiant_act_core *c, struct radiant_act_proc *p,
		 int32_t n)
{
	struct radiant_act_fan *f = fan_of(c);
	int32_t speed = f->requested;
	int32_t count = n < 0 ? -n : n;

	for (int32_t i = 0; i < count; i++) {
		if (f->cfg.steps != 0u) {
			int32_t s = radiant_act_fan_percent_to_step((uint8_t)speed,
								    f->cfg.steps) +
				    (n > 0 ? 1 : -1);

			s = s < 0 ? 0 : (s > f->cfg.steps ? f->cfg.steps : s);
			speed = s * 100 / f->cfg.steps;
		} else {
			int32_t lowest = f->cfg.lowest != RADIANT_ACT_FAN_LOWEST_STEPPED
						 ? f->cfg.lowest
						 : 1;
			int64_t size = 0;

			if (!radiant_act_param(c, RADIANT_ACT_FAN_P_STEP_SIZE,
					       &size) ||
			    size == 0) {
				size = RADIANT_ACT_FAN_STEP_SIZE_DEFAULT;
			}
			if (n > 0) {
				speed = speed == 0 ? lowest
						   : (speed + size > 100
							      ? 100
							      : (int32_t)(speed + size));
			} else {
				speed = speed <= lowest
						? 0
						: (speed - size < lowest
							   ? lowest
							   : (int32_t)(speed - size));
			}
		}
	}
	/* OWNER-PENDING: STEP at the ends of the range: a STEP that leaves
	 * the speed where it is completes *already there* here (the model);
	 * a suspension's saturated STEP is *blocked: at limit* (decision 54),
	 * and 12.5 says only "the ends saturate". */
	go(c, p, (uint8_t)speed);
}

static void toggle(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_fan *f = fan_of(c);

	go(c, p, f->requested != 0u ? 0u
				    : radiant_act_fan_accepted(f, f->last_on));
}

static bool handle(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_fan *f = fan_of(c);

	switch (p->opcode) {
	case OP(MOVE_TO):
		go(c, p, radiant_act_fan_accepted(f, (uint8_t)p->f.p[0]));
		return true;
	case OP(STEP):
		step(c, p, p->f.p[1]);
		return true;
	case OP(STOP):
		stop(c, p);
		return true;
	case OP(CANCEL):
		cancel(c, p);
		return true;
	case RADIANT_ACT_FAN_OP_SET_OSCILLATION: {
		bool on = p->f.p[0] != 0;

		if (on == f->oscillating) {
			radiant_act_done(c, p, ST(BASIS_ALREADY));
			return true;
		}
		f->oscillating = on;
		radiant_act_state_page_changed(c);
		radiant_act_done(c, p, ST(BASIS_MEASURED));
		return true;
	}
	default:
		return false;
	}
}

static bool validate(struct radiant_act_core *c, struct radiant_act_proc *p,
		     uint8_t *state, uint8_t *reason)
{
	(void)c;
	if ((p->opcode == OP(MOVE_TO) && p->f.p[0] > 100) ||
	    (p->opcode == RADIANT_ACT_FAN_OP_SET_OSCILLATION && p->f.p[0] > 1)) {
		*state = ST(REJECTED);
		*reason = R(OUT_OF_RANGE);
		return true;
	}
	return false;
}

static bool action(struct radiant_act_core *c, struct radiant_act_proc *p,
		   uint8_t act, int32_t value)
{
	struct radiant_act_fan *f = fan_of(c);

	switch (act) {
	case RADIANT_ACT_A_STEP:
		step(c, p, value);
		return true;
	case RADIANT_ACT_A_GOTO:
		go(c, p, radiant_act_fan_accepted(f, value > 100 ? 100u
								 : (uint8_t)value));
		return true;
	case RADIANT_ACT_A_TOGGLE:
		toggle(c, p);
		return true;
	case RADIANT_ACT_A_STOP:
		stop(c, p);
		return true;
	default:
		return false;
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
		*act = RADIANT_ACT_A_TOGGLE;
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

/* A procedure of the fan's own: the controls (LOCAL, the rider's rank),
 * the automation and the fallback (COMPONENT). */
static struct radiant_act_proc *own_proc(struct radiant_act_core *c,
					 uint8_t slot, uint8_t opcode,
					 uint8_t rank)
{
	struct radiant_act_proc *p = radiant_act_proc_new(c);

	p->slot = slot;
	p->opcode = opcode;
	p->f.opcode = opcode;
	p->cls = CLS(MOTION);
	p->transport = RADIANT_ACT_TRANSPORT_RADIANT;
	p->arrived = c->now;
	p->reported = true;
	p->rank = rank;
	return p;
}

/* Fan.fallback: communication loss with *safe position after T* stops
 * the fan; not before a controller is heard (comm_loss_once_heard, owner
 * ruling 91: one started at its own knob keeps running). */
static void fallback(struct radiant_act_core *c)
{
	stop(c, own_proc(c, RADIANT_ACT_COMPONENT, OP(STOP),
			 RADIANT_ACT_RANK_CONTROLLER));
}

static void tick(struct radiant_act_core *c)
{
	struct radiant_act_fan *f = fan_of(c);
	int64_t dt = f->has_last_tick ? c->now - f->last_tick : 0;
	double rate;
	double stepv;
	bool settled;
	struct radiant_act_proc *m;

	f->has_last_tick = true;
	f->last_tick = c->now;
	if (f->requested != 0u) {
		f->last_on = f->requested;
	}
	m = radiant_act_motion(c);
	/* arrived, to within the float sum's error: a procedure in progress
	 * completes now rather than wait on a hair forever */
	settled = fabs_(f->speed - (double)f->requested) < 1e-9;
	if (settled && (m == NULL || radiant_act_proc_terminal(m))) {
		return;
	}
	rate = 100.0 / ((double)f->requested > f->speed ? f->cfg.spin_up_ms
							: f->cfg.spin_down_ms);
	stepv = rate * (double)dt;
	if (settled || fabs_((double)f->requested - f->speed) <= stepv) {
		f->speed = (double)f->requested;
		radiant_act_state_page_changed(c);
		if (m != NULL && !radiant_act_proc_terminal(m)) {
			/* the fan's own (its controls, automation, fallback)
			 * are reported too */
			radiant_act_set(c, m, ST(COMPLETED), completion_basis(f),
					-1, -1);
		}
	} else {
		uint8_t shown = round_speed(f->speed);
		bool changing = fabs_(f->speed - (double)f->requested) >= 0.5;

		if ((double)f->requested > f->speed) {
			f->speed += stepv;
		} else {
			f->speed -= stepv;
		}
		/* 12.5: page 1's speed or changing bit is a new snapshot */
		if (round_speed(f->speed) != shown ||
		    (fabs_(f->speed - (double)f->requested) >= 0.5) != changing) {
			radiant_act_state_page_changed(c);
		}
	}
}

/* ── Local actions ──────────────────────────────────────────────────────── */

struct radiant_act_proc *radiant_act_fan_local_speed(struct radiant_act_core *c,
						     radiant_act_ms_t now,
						     uint8_t target)
{
	struct radiant_act_fan *f = fan_of(c);
	uint8_t before = f->requested;
	struct radiant_act_proc *p;

	c->now = now;
	target = target > 100u ? 100u : target;
	p = own_proc(c, RADIANT_ACT_LOCAL, OP(MOVE_TO), RADIANT_ACT_RANK_RIDER);
	p->f.p[0] = target;
	p->f.present = 1u;
	go(c, p, radiant_act_fan_accepted(f, target));
	/* as the common pipeline: a refused press starts no override */
	if (!radiant_act_proc_terminal(p) || p->state == ST(COMPLETED)) {
		radiant_act_override_note(c, p);
	}
	/* no longer stopped by rule (owner ruling 88) */
	if (f->requested != before && f->requested != 0u &&
	    radiant_act_left_fallback(c)) {
		radiant_act_state_page_changed(c);
	}
	return p;
}

/* _Moving.motion_gate without its report (the automation asks first). */
static bool gate_refuses(struct radiant_act_core *c, bool to_safe)
{
	if (c->locked) {
		return true;
	}
	if (c->mode == ST(MODE_TRANSPORT) || c->mode == ST(MODE_STORAGE) ||
	    c->mode == ST(MODE_SETUP) || c->mode == ST(MODE_SERVICE)) {
		return true; /* service: the fan's automation is no service slot */
	}
	return radiant_act_fault_bit(c) && !to_safe;
}

bool radiant_act_fan_automatic(struct radiant_act_core *c, radiant_act_ms_t now,
			       uint8_t target, uint8_t reason)
{
	struct radiant_act_fan *f = fan_of(c);
	struct radiant_act_proc *p;
	uint8_t before;
	uint8_t ev[3];

	c->now = now;
	if (c->mode != ST(MODE_AUTOMATIC) || radiant_act_override_active(c)) {
		return false;
	}
	before = f->requested;
	target = radiant_act_fan_accepted(f, target > 100u ? 100u : target);
	/* the guards of go(), with the automation's battery threshold: an
	 * increase on a low battery is refused (12.6; the rider's only at
	 * critical, owner ruling 44) */
	if ((radiant_act_battery_low(c) && target > f->requested) ||
	    gate_refuses(c, (double)target <= f->speed)) {
		return false;
	}
	p = own_proc(c, RADIANT_ACT_COMPONENT, OP(MOVE_TO),
		     RADIANT_ACT_RANK_AUTOMATION);
	radiant_act_supersede_motion(c, p);
	f->requested = target;
	if (target != 0u) {
		(void)radiant_act_left_fallback(c); /* no longer stopped by
						     * rule (ruling 83) */
	}
	p->state = ST(EXECUTING);
	c->decision_reason = reason;
	c->has_target_rank = true;
	c->target_rank = RADIANT_ACT_RANK_AUTOMATION;
	ev[0] = reason;
	ev[1] = before;
	ev[2] = f->requested;
	(void)radiant_act_log_event(c, RADIANT_ACT_EV_AUTOMATIC_CHANGE, ev, 3);
	radiant_act_state_page_changed(c); /* page 1's requested speed (12.5) */
	return true;
}

void radiant_act_fan_tacho(struct radiant_act_core *c, bool failed)
{
	struct radiant_act_fan *f = fan_of(c);
	const struct radiant_act_fault fault = {
		.severity = 1,    /* degraded */
		.part = 4,        /* sensor */
		.failure = 3,     /* disconnected, or no signal */
		.maker_code = 0xFF,
	};

	if (f->tacho_failed == failed) {
		return;
	}
	f->tacho_failed = failed;
	if (failed) {
		radiant_act_raise_fault(c, &fault, true);
	} else {
		(void)radiant_act_clear_fault(c, &fault);
	}
	radiant_act_state_page_changed(c);
}

/* ── Pages ──────────────────────────────────────────────────────────────── */

void radiant_act_fan_page1_encode(const struct radiant_act_fan_page1 *p,
				  uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_STATE;
	out[1] = (uint8_t)((p->seq & 0x0Fu) | (uint8_t)((p->mode & 0x0Fu) << 4));
	out[2] = p->requested;
	out[3] = p->speed;
	out[4] = (uint8_t)((p->basis & 3u) | (p->changing ? 0x04u : 0u) |
			   (p->fault ? 0x08u : 0u) | (p->override ? 0x10u : 0u) |
			   (p->at_fallback ? 0x20u : 0u) |
			   (p->request_present ? 0x40u : 0u) |
			   (p->oscillating ? 0x80u : 0u));
	out[5] = p->last_state & 0x0Fu;
	out[6] = p->decision_reason;
	out[7] = 0xFF;
}

int radiant_act_fan_page1_decode(const uint8_t in[8],
				 struct radiant_act_fan_page1 *p)
{
	if (in[0] != RADIANT_ACT_PAGE_STATE) {
		return -EINVAL;
	}
	p->seq = in[1] & 0x0Fu;
	p->mode = in[1] >> 4;
	p->requested = in[2];
	p->speed = in[3];
	p->basis = in[4] & 3u;
	p->changing = (in[4] & 0x04u) != 0u;
	p->fault = (in[4] & 0x08u) != 0u;
	p->override = (in[4] & 0x10u) != 0u;
	p->at_fallback = (in[4] & 0x20u) != 0u;
	p->request_present = (in[4] & 0x40u) != 0u;
	p->oscillating = (in[4] & 0x80u) != 0u;
	p->last_state = in[5] & 0x0Fu;
	p->decision_reason = in[6];
	return 0;
}

void radiant_act_fan_page1_now(struct radiant_act_core *c,
			       struct radiant_act_fan_page1 *p)
{
	struct radiant_act_fan *f = fan_of(c);
	uint8_t state;
	uint8_t slot;
	bool changing = fabs_(f->speed - (double)f->requested) >= 0.5;

	radiant_act_last(c, &state, &slot);
	p->seq = c->seq;
	p->mode = c->mode;
	p->requested = f->requested;
	p->speed = round_speed(f->speed);
	p->basis = completion_basis(f);
	p->changing = changing;
	p->fault = radiant_act_fault_bit(c);
	p->override = radiant_act_override_active(c);
	p->at_fallback = c->at_fallback;
	/* page 1 "request present": a requested change is outstanding (owner
	 * ruling 2026-12-19): set while the fan is on its way */
	p->request_present = changing;
	p->oscillating = f->oscillating;
	p->last_state = state;
	p->decision_reason = c->decision_reason;
}

static void page1(struct radiant_act_core *c, uint8_t out[8])
{
	struct radiant_act_fan_page1 p;

	radiant_act_fan_page1_now(c, &p);
	radiant_act_fan_page1_encode(&p, out);
}

/* ── Fan Data ───────────────────────────────────────────────────────────── */

int radiant_act_fan_data_encode(const struct radiant_act_fan_data *d,
				uint8_t *out, size_t cap)
{
	size_t n = 7;

	if ((d->flags & ~RADIANT_ACT_FAN_DATA_F_REASON) != 0u) {
		return -EINVAL;
	}
	if (d->flags & RADIANT_ACT_FAN_DATA_F_REASON) {
		n++;
	}
	if (cap < n) {
		return -EINVAL;
	}
	out[0] = (uint8_t)(d->flags & 0xFFu);
	out[1] = (uint8_t)(d->flags >> 8);
	out[2] = d->mode;
	out[3] = d->requested;
	out[4] = d->speed;
	out[5] = d->status;
	out[6] = d->last_state & 0x0Fu;
	if (d->flags & RADIANT_ACT_FAN_DATA_F_REASON) {
		out[7] = d->decision_reason;
	}
	return (int)n;
}

int radiant_act_fan_data_decode(const uint8_t *in, size_t len,
				struct radiant_act_fan_data *d)
{
	if (len < 7u) {
		return -EINVAL;
	}
	memset(d, 0, sizeof(*d));
	d->flags = (uint16_t)(in[0] | (in[1] << 8));
	d->mode = in[2];
	d->requested = in[3];
	d->speed = in[4];
	d->status = in[5];
	d->last_state = in[6] & 0x0Fu;
	d->decision_reason = 0xFF;
	if (d->flags & RADIANT_ACT_FAN_DATA_F_REASON) {
		if (len < 8u) {
			return -EINVAL;
		}
		d->decision_reason = in[7];
	}
	return 0;
}

int radiant_act_fan_data(struct radiant_act_core *c, uint8_t *out, size_t cap)
{
	uint8_t p1[8];
	struct radiant_act_fan_data d;

	page1(c, p1);
	d.flags = RADIANT_ACT_FAN_DATA_F_REASON;
	d.mode = c->mode;
	d.requested = fan_of(c)->requested;
	d.speed = p1[3];
	d.status = p1[4];
	d.last_state = p1[5] & 0x0Fu;
	d.decision_reason = c->decision_reason;
	return radiant_act_fan_data_encode(&d, out, cap);
}

/* ── Declarations (12.4) ────────────────────────────────────────────────── */

void radiant_act_fan_decl16_encode(uint8_t feedback, bool stepped, uint8_t steps,
				   uint8_t lowest, uint8_t out[8])
{
	uint8_t v[3] = { (uint8_t)((feedback & 3u) | (stepped ? 0x10u : 0u)),
			 steps, lowest };

	radiant_act_p57_encode(RADIANT_ACT_FAN_DECL_FAN, v, sizeof(v), out);
}

int radiant_act_fan_decl16_decode(const uint8_t in[8], uint8_t *feedback,
				  bool *stepped, uint8_t *steps, uint8_t *lowest)
{
	if (in[0] != RADIANT_ACT_PAGE_DECLARATION ||
	    in[1] != RADIANT_ACT_FAN_DECL_FAN) {
		return -EINVAL;
	}
	*feedback = in[2] & 3u;
	*stepped = (in[2] & 0x10u) != 0u;
	*steps = in[3];
	*lowest = in[4];
	return 0;
}

void radiant_act_fan_decl17_encode(uint16_t spin_up_ms, uint16_t spin_down_ms,
				   uint8_t out[8])
{
	uint8_t v[4];

	radiant_act_put_le(v, spin_up_ms, 2);
	radiant_act_put_le(&v[2], spin_down_ms, 2);
	radiant_act_p57_encode(RADIANT_ACT_FAN_DECL_SPIN, v, sizeof(v), out);
}

static bool declaration(struct radiant_act_core *c, uint8_t i, uint8_t out[8])
{
	struct radiant_act_fan *f = fan_of(c);

	switch (i) {
	case 0:
		radiant_act_fan_decl16_encode(f->cfg.feedback, f->cfg.steps != 0u,
					      f->cfg.steps != 0u ? f->cfg.steps : 1u,
					      f->cfg.lowest, out);
		return true;
	case 1:
		radiant_act_fan_decl17_encode(f->cfg.spin_up_ms,
					      f->cfg.spin_down_ms, out);
		return true;
	default:
		return false;
	}
}

/* ── Control Point bodies ───────────────────────────────────────────────── */

const struct radiant_act_layout radiant_act_fan_osc_layout = {
	2, { { 1u, 0u }, { 1u, RADIANT_ACT_PF_OPTIONAL | RADIANT_ACT_PF_REASON } }
};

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

size_t radiant_act_fan_set_speed_body(uint8_t percent, uint8_t reason,
				      uint8_t out[3])
{
	return body2(OP(MOVE_TO), percent, reason, out);
}

size_t radiant_act_fan_set_oscillation_body(bool on, uint8_t reason,
					    uint8_t out[3])
{
	return body2(RADIANT_ACT_FAN_OP_SET_OSCILLATION, on ? 1u : 0u, reason,
		     out);
}

/* ── The kind ───────────────────────────────────────────────────────────── */

#define PD_FAN (RADIANT_ACT_PD_WRITABLE | RADIANT_ACT_PD_PERSISTS | \
		RADIANT_ACT_PD_HAS_MIN | RADIANT_ACT_PD_HAS_MAX | \
		RADIANT_ACT_PD_HAS_DEF)

static const struct radiant_act_param_def fan_params[] = {
	{ RADIANT_ACT_FAN_P_STEP_SIZE, RADIANT_ACT_T_U8, RADIANT_ACT_U_PCT,
	  PD_FAN, RADIANT_ACT_SETCLS_CONFIG, 0, 1, 1, 100, 0,
	  RADIANT_ACT_FAN_STEP_SIZE_DEFAULT, "step size", NULL },
};

static const uint8_t fan_teach[][2] = {
	{ RADIANT_ACT_A_STEP, 1 },      /* faster */
	{ RADIANT_ACT_A_STEP, 0xFF },   /* slower */
	{ RADIANT_ACT_A_TOGGLE, 0xFF }, /* on/off */
};

const struct radiant_act_kind_ops radiant_act_fan_ops = {
	.kind_op_class = { [0] = CLS(MODE) },
	.kind_layouts = { [0] = &radiant_act_fan_osc_layout },
	.params = fan_params,
	.nparams = 1,
	.teach_list = fan_teach,
	.nteach = 3,
	.validate = validate,
	.handle = handle,
	.action = action,
	.default_action = default_action,
	.fallback = fallback,
	.comm_loss_once_heard = true,
	.stop_motion = stop_motion,
	.motion_survives = motion_survives,
	.on_power_loss = on_power_loss,
	.tick = tick,
	.page1 = page1,
	.declaration = declaration,
};
