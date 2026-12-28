/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_suspension.c - the suspension kind (docs/radiant-actuator.md
 * section 25) on radiant_act_core. See radiant_act_suspension.h.
 *
 * Provenance: this project's own specification; the reference model is
 * tools/ant_component.py class Suspension, followed rule for rule, so the
 * parity transcripts of tools/ec_kind_parity.py suspension match byte for
 * byte. No ANT+ document was read for it.
 */
#include <errno.h>
#include <string.h>

#include <radiant/radiant_act_suspension.h>

#define ST(x)  RADIANT_ACT_##x
#define R(x)   RADIANT_ACT_R_##x
#define OP(x)  RADIANT_ACT_OP_##x
#define CLS(x) RADIANT_ACT_CLS_##x

static struct radiant_act_susp *susp_of(struct radiant_act_core *c)
{
	return c->kind_state;
}

/* ── Configuration ──────────────────────────────────────────────────────── */

static void reference(struct radiant_act_susp_config *sc, uint8_t type,
		      uint8_t n)
{
	memset(sc, 0, sizeof(*sc));
	sc->element_type = type;
	sc->nsettings = n;
	for (uint8_t i = 0; i < n; i++) {
		sc->settings[i].semantic = i;  /* open, support, firm, lock */
		sc->settings[i].rank = i;
	}
	sc->power_loss = RADIANT_ACT_SUSP_PL_HOLDS;
	sc->fallback_hold = false;
	sc->fallback_setting = RADIANT_ACT_SUSP_OPEN;
	sc->total_travel = RADIANT_ACT_SUSP_TRAVEL_UNKNOWN;
	sc->change_ms = 150;
	sc->travel = false;
	/* the model's declaration 17 */
	sc->wake_sources = 0x13;
	sc->awake_10s = 180;
	sc->keepalive_10ms = 10;
	sc->max_waiting = 0xFF;
	sc->standby_5ms = 50;
}

void radiant_act_susp_config_fork(struct radiant_act_susp_config *sc)
{
	reference(sc, RADIANT_ACT_SUSP_TYPE_FORK, 4);
}

void radiant_act_susp_config_shock(struct radiant_act_susp_config *sc)
{
	reference(sc, RADIANT_ACT_SUSP_TYPE_SHOCK, 3);
}

int radiant_act_susp_init(struct radiant_act_susp *s,
			  const struct radiant_act_susp_config *sc)
{
	uint8_t seen = 0;

	if (sc->nsettings == 0u || sc->nsettings > RADIANT_ACT_SUSP_SETTINGS_MAX) {
		return -EINVAL;
	}
	for (uint8_t i = 0; i < sc->nsettings; i++) {
		uint8_t sem = sc->settings[i].semantic;

		if (sem <= RADIANT_ACT_SUSP_LOCK) {
			if (seen & (1u << sem)) {
				return -EINVAL;  /* 25.1: ids 0-3 at most once */
			}
			seen |= (uint8_t)(1u << sem);
		} else if (!(sem >= 16u && sem <= 31u) &&
			   !(sem >= 0xF0u && sem <= 0xFCu)) {
			return -EINVAL;  /* 25.1 row 18: no semantic id */
		}
	}
	/* declaration 16 byte 5: the fallback is one of the settings */
	{
		bool found = false;

		for (uint8_t i = 0; i < sc->nsettings; i++) {
			found |= sc->settings[i].semantic == sc->fallback_setting;
		}
		if (!sc->fallback_hold && !found) {
			return -EINVAL;
		}
	}
	memset(s, 0, sizeof(*s));
	s->cfg = *sc;
	if (s->cfg.change_ms == 0u) {
		s->cfg.change_ms = 1;
	}
	s->setting = sc->settings[0].semantic;
	s->travel_in_use = RADIANT_ACT_SUSP_TRAVEL_UNKNOWN;
	return 0;
}

void radiant_act_susp_configure(const struct radiant_act_susp_config *sc,
				struct radiant_act_config *cfg)
{
	cfg->kind = RADIANT_ACT_KIND_SUSPENSION;
	cfg->modes = (1u << ST(MODE_MANUAL)) | (1u << ST(MODE_AUTOMATIC)) |
		     (1u << ST(MODE_TRANSPORT)) | (1u << ST(MODE_SERVICE));
	cfg->has_lock = true;
	cfg->moving = true;
	cfg->motion_ops_20 = (uint16_t)((1u << (OP(SET_POSITION) - 0x20u)) |
					(1u << (OP(STEP) - 0x20u)) |
					(1u << (OP(TOGGLE) - 0x20u)));
	cfg->features = RADIANT_ACT_FB_PARAMETERS | RADIANT_ACT_FB_HISTORY |
			RADIANT_ACT_FB_AUTOMATIC |
			(sc->travel ? RADIANT_ACT_SUSP_FB_TRAVEL : 0u);
	cfg->latency_radiant = ST(LATENCY_B);
	cfg->latency_ble = ST(LATENCY_C);
	cfg->observer_period = RADIANT_ACT_PERIOD_STANDBY;
}

bool radiant_act_susp_has(const struct radiant_act_susp *s, uint8_t semantic)
{
	for (uint8_t i = 0; i < s->cfg.nsettings; i++) {
		if (s->cfg.settings[i].semantic == semantic) {
			return true;
		}
	}
	return false;
}

/* The semantic ids by firmness rank, softest first (Python's sorted():
 * stable, equal ranks keep the list's order). */
static uint8_t by_rank(const struct radiant_act_susp *s,
		       uint8_t out[RADIANT_ACT_SUSP_SETTINGS_MAX])
{
	uint8_t rank[RADIANT_ACT_SUSP_SETTINGS_MAX];
	uint8_t n = s->cfg.nsettings;

	for (uint8_t i = 0; i < n; i++) {
		uint8_t sem = s->cfg.settings[i].semantic;
		uint8_t r = s->cfg.settings[i].rank;
		uint8_t j = i;

		while (j > 0u && rank[j - 1u] > r) {
			rank[j] = rank[j - 1u];
			out[j] = out[j - 1u];
			j--;
		}
		rank[j] = r;
		out[j] = sem;
	}
	return n;
}

uint8_t radiant_act_susp_toggle_setting(struct radiant_act_core *c)
{
	struct radiant_act_susp *s = susp_of(c);
	uint8_t order[RADIANT_ACT_SUSP_SETTINGS_MAX];
	uint8_t n = by_rank(s, order);
	int64_t v = -1;

	if (radiant_act_param(c, RADIANT_ACT_SUSP_P_TOGGLE, &v) && v >= 0 &&
	    v <= 0xFF && radiant_act_susp_has(s, (uint8_t)v) &&
	    v != RADIANT_ACT_SUSP_OPEN) {
		return (uint8_t)v;
	}
	/* the firmest below lock (and not open), else the firmest */
	for (uint8_t i = n; i > 0u; i--) {
		uint8_t sem = order[i - 1u];

		if (sem != RADIANT_ACT_SUSP_LOCK && sem != RADIANT_ACT_SUSP_OPEN) {
			return sem;
		}
	}
	return order[n - 1u];
}

/* ── Motion ─────────────────────────────────────────────────────────────── */

/* _remaining_s: whole seconds, rounded up, at most 0xFC. */
static uint8_t remaining_s(uint32_t ms)
{
	uint32_t s = (ms + 999u) / 1000u;

	return s > 0xFCu ? 0xFCu : (uint8_t)s;
}

/* The setting the element is going to, or has. */
static uint8_t base_setting(const struct radiant_act_susp *s)
{
	return s->has_target ? s->target : s->setting;
}

/* Suspension._change: the motion guards, then the new target. */
static void change(struct radiant_act_core *c, struct radiant_act_proc *p,
		   uint8_t target)
{
	struct radiant_act_susp *s = susp_of(c);
	/* owner ruling 44: a change to the fallback setting, the safe state,
	 * passes a critical battery */
	bool safe = !s->cfg.fallback_hold && target == s->cfg.fallback_setting;

	if (radiant_act_motion_gate(c, p, !safe, false, false)) {
		return;
	}
	if (!safe && target != base_setting(s) && radiant_act_left_fallback(c)) {
		radiant_act_state_page_changed(c); /* 9: it goes elsewhere */
	}
	radiant_act_supersede_motion(c, p);
	if (target == s->setting) {
		s->has_target = false;
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return;
	}
	s->has_target = true;
	s->target = target;
	s->t0 = c->now;
	radiant_act_set(c, p, ST(EXECUTING), R(NONE), 0,
			remaining_s(s->cfg.change_ms));
}

/* Suspension.do_step: by firmness rank, saturating at the ends. */
static void step(struct radiant_act_core *c, struct radiant_act_proc *p,
		 int32_t n)
{
	struct radiant_act_susp *s = susp_of(c);
	uint8_t order[RADIANT_ACT_SUSP_SETTINGS_MAX];
	uint8_t count = by_rank(s, order);
	uint8_t base = base_setting(s);
	int32_t i = -1;
	int32_t j;

	for (uint8_t k = 0; k < count; k++) {
		if (order[k] == base) {
			i = k;
			break;
		}
	}
	if (i < 0) {
		/* not one of the settings (a toggle to an open the element
		 * does not have): no rank to step from */
		radiant_act_set(c, p, ST(REJECTED), R(NOT_SUPPORTED), -1, -1);
		return;
	}
	j = i + n;
	j = j < 0 ? 0 : (j > (int32_t)count - 1 ? (int32_t)count - 1 : j);
	if (j == i) {
		/* OWNER-PENDING: STEP at limit: no setting left that way is
		 * *blocked: at limit* (25.3, decision 54, the model and the
		 * traces); the fan completes *already there* instead, and the
		 * rule across kinds is not ruled yet. */
		radiant_act_set(c, p, ST(BLOCKED), R(AT_LIMIT), -1, -1);
		return;
	}
	change(c, p, order[j]);
}

static void toggle(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_susp *s = susp_of(c);

	if (!radiant_act_susp_has(s, RADIANT_ACT_SUSP_OPEN)) {
		/* an element without *open* has nothing to toggle between
		 * (25.3); the model has no such element */
		radiant_act_set(c, p, ST(REJECTED), R(NOT_SUPPORTED), -1, -1);
		return;
	}
	change(c, p, base_setting(s) == RADIANT_ACT_SUSP_OPEN
			     ? radiant_act_susp_toggle_setting(c)
			     : RADIANT_ACT_SUSP_OPEN);
}

static bool handle(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	switch (p->opcode) {
	case OP(SET_POSITION):
		change(c, p, (uint8_t)p->f.p[0]);
		return true;
	case OP(STEP):
		step(c, p, p->f.p[1]);
		return true;
	case OP(TOGGLE):
		toggle(c, p);
		return true;
	default:
		return false;  /* STOP and CANCEL: the core's, with stop_motion */
	}
}

static bool validate(struct radiant_act_core *c, struct radiant_act_proc *p,
		     uint8_t *state, uint8_t *reason)
{
	if (p->opcode == OP(SET_POSITION) &&
	    (p->f.p[0] < 0 || p->f.p[0] > 0xFF ||
	     !radiant_act_susp_has(susp_of(c), (uint8_t)p->f.p[0]))) {
		*state = ST(REJECTED);
		*reason = R(OUT_OF_RANGE);
		return true;
	}
	return false;
}

static bool action(struct radiant_act_core *c, struct radiant_act_proc *p,
		   uint8_t act, int32_t value)
{
	switch (act) {
	case RADIANT_ACT_A_STEP:
		step(c, p, value);
		return true;
	case RADIANT_ACT_A_GOTO:
		if (value < 0 || value > 0xFF ||
		    !radiant_act_susp_has(susp_of(c), (uint8_t)value)) {
			radiant_act_set(c, p, ST(REJECTED), R(OUT_OF_RANGE), -1, -1);
			return true;
		}
		change(c, p, (uint8_t)value);
		return true;
	case RADIANT_ACT_A_TOGGLE:
		toggle(c, p);
		return true;
	default:
		return false;  /* stop: the core's; the rest not supported */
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

static void stop_motion(struct radiant_act_core *c)
{
	susp_of(c)->has_target = false;
}

/* A STOP's own change in p->data (owner ruling 2026-12-19, actuator 9):
 * the setting it goes back to after it + 1 (0 none), and whether it is a
 * STOP's own change. */
#define D_THEN   1
#define D_RETURN 2

/* Suspension._own_change: a STOP's own change (slot COMPONENT), timed from
 * `t0`; then (`then` >= 0) back to `then`. */
static void own_change(struct radiant_act_core *c, uint8_t target,
		       radiant_act_ms_t t0, int32_t then)
{
	struct radiant_act_susp *s = susp_of(c);
	struct radiant_act_proc *p = radiant_act_proc_new(c);

	p->slot = RADIANT_ACT_COMPONENT;
	p->opcode = OP(SET_POSITION);
	p->f.opcode = OP(SET_POSITION);
	p->cls = CLS(MOTION);
	p->transport = RADIANT_ACT_TRANSPORT_RADIANT;
	p->arrived = c->now;
	p->reported = true;
	p->rank = RADIANT_ACT_RANK_CONTROLLER;
	radiant_act_supersede_motion(c, p);
	s->has_target = true;
	s->target = target;
	s->t0 = t0;
	p->data[D_THEN] = then + 1;
	p->data[D_RETURN] = 1;
	p->state = ST(EXECUTING);
}

/* Suspension.stop_default: a damper left between two settings is in none
 * the rider chose. The setting changes only when a change completes (a
 * product applies it to the valve then), so a change stopped leaves the
 * damper at the setting it began from: RETURN, which KEEP is the same as
 * here. A STOP's own change finishes, but not in teach (16.6). */
static uint8_t stop_default(struct radiant_act_core *c,
			    const struct radiant_act_proc *p)
{
	return p->data[D_RETURN] != 0 && !c->teach ? RADIANT_ACT_STOP_FINISH
						   : RADIANT_ACT_STOP_RETURN;
}

/* KEEP and RETURN are one here (the reported setting is the one the change
 * began from until it completes): the core's stop. */
static bool stop_as(struct radiant_act_core *c, struct radiant_act_proc *p,
		    uint8_t policy)
{
	struct radiant_act_susp *s = susp_of(c);
	uint8_t target;
	radiant_act_ms_t t0;

	if (policy == RADIANT_ACT_STOP_FINISH) {
		return true;
	}
	if (policy != RADIANT_ACT_STOP_FINISH_RETURN || !s->has_target ||
	    c->teach) {                     /* 16.6: no move starts in teach */
		return false;
	}
	target = s->target;
	t0 = s->t0;
	s->has_target = false;                  /* stop_motion */
	radiant_act_set(c, p, ST(CANCELLED), R(NONE), -1, -1);
	own_change(c, target, t0, s->setting);
	return true;
}

/* A restart drops the change with its procedure (the model's
 * _drop_procedures): nothing would finish it. */
static void drop_procedures(struct radiant_act_core *c)
{
	susp_of(c)->has_target = false;
}

/* Suspension.motion_survives: the common rule (12.12, 9); the element's
 * own fallback to its safe setting goes on under a fault or a low
 * battery. Default for the least damage (owner ruling 2026-12-19): a
 * commanded change stops, since a damper between two settings is still
 * rideable and a faulty valve drive pushed on is not. A low battery is a
 * warning (owner ruling 44): a commanded change goes on, and stops when the
 * battery becomes critical. The lock ends either, but not a fallback under a
 * critical battery (owner ruling 2026-12-27). */
static bool motion_survives(struct radiant_act_core *c,
			    const struct radiant_act_proc *p, uint8_t reason)
{
	if (reason == R(BATTERY) && radiant_act_battery_warns(c)) {
		return true;
	}
	if (reason == R(LOCKED)) {
		return radiant_act_fallback_finishes(c);
	}
	return p->slot == RADIANT_ACT_COMPONENT &&
	       (reason == R(FAULT) || reason == R(BATTERY));
}

/* Suspension.fallback: communication loss with *safe after T* goes to the
 * fallback setting, as the component's own procedure (no report). */
static void fallback(struct radiant_act_core *c)
{
	struct radiant_act_susp *s = susp_of(c);
	struct radiant_act_proc *p;

	if (s->cfg.fallback_hold) {
		return;  /* declaration 16 byte 4 bit 2: the fallback is hold */
	}
	p = radiant_act_proc_new(c);
	p->slot = RADIANT_ACT_COMPONENT;
	p->opcode = OP(SET_POSITION);
	p->f.opcode = OP(SET_POSITION);
	p->cls = CLS(MOTION);
	p->transport = RADIANT_ACT_TRANSPORT_RADIANT;
	p->arrived = c->now;
	p->reported = true;
	p->rank = RADIANT_ACT_RANK_CONTROLLER;
	radiant_act_supersede_motion(c, p);
	s->has_target = true;
	s->target = s->cfg.fallback_setting;
	s->t0 = c->now;
	p->state = ST(EXECUTING);
}

static void tick(struct radiant_act_core *c)
{
	struct radiant_act_susp *s = susp_of(c);
	struct radiant_act_proc *m = radiant_act_motion(c);

	if (m == NULL || m->state != ST(EXECUTING) || !s->has_target ||
	    c->now - s->t0 < (radiant_act_ms_t)s->cfg.change_ms) {
		return;
	}
	s->setting = s->target;
	s->has_target = false;
	radiant_act_state_page_changed(c);
	if (m->slot == RADIANT_ACT_COMPONENT) {
		/* the component's own (the fallback, a STOP's): no report */
		m->state = ST(COMPLETED);
		c->motion = RADIANT_ACT_NO_PROC;
		if (m->data[D_THEN] != 0 &&
		    (uint8_t)(m->data[D_THEN] - 1) != s->setting) {
			own_change(c, (uint8_t)(m->data[D_THEN] - 1), c->now, -1);
		}
	} else {
		/* no setting sensor: assumed (25.2 byte 4) */
		radiant_act_set(c, m, ST(COMPLETED), ST(BASIS_ASSUMED), -1, -1);
	}
}

/* ── Local actions ──────────────────────────────────────────────────────── */

bool radiant_act_susp_automatic(struct radiant_act_core *c, radiant_act_ms_t now,
				uint8_t semantic, uint8_t reason)
{
	struct radiant_act_susp *s = susp_of(c);
	uint8_t ev[3];

	c->now = now;
	/* the model's order: the override check may end an override */
	/* a change in flight (a command or the fallback) is not overtaken:
	 * its completion would overwrite the automation's setting with no
	 * event (ambiguity, the model follows) */
	/* a setting change is powered: below the threshold it waits (9) */
	if (c->mode != ST(MODE_AUTOMATIC) || c->teach || c->locked ||
	    radiant_act_override_active(c) || semantic == s->setting ||
	    !radiant_act_susp_has(s, semantic) || s->has_target ||
	    radiant_act_battery_low(c)) {
		return false;
	}
	ev[0] = reason;
	ev[1] = s->setting;
	ev[2] = semantic;
	s->setting = semantic;
	if (s->cfg.fallback_hold || semantic != s->cfg.fallback_setting) {
		(void)radiant_act_left_fallback(c); /* owner ruling 83 */
	}
	c->decision_reason = reason;
	c->has_target_rank = true;
	c->target_rank = RADIANT_ACT_RANK_AUTOMATION;
	(void)radiant_act_log_event(c, RADIANT_ACT_EV_AUTOMATIC_CHANGE, ev, 3);
	radiant_act_state_page_changed(c);
	return true;
}

void radiant_act_susp_travel(struct radiant_act_core *c, uint16_t travel)
{
	susp_of(c)->travel_in_use = travel;
}

/* ── Pages ──────────────────────────────────────────────────────────────── */

void radiant_act_susp_page1_encode(const struct radiant_act_susp_page1 *p,
				   uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_STATE;
	out[1] = (uint8_t)((p->seq & 0x0Fu) | (uint8_t)((p->mode & 0x0Fu) << 4));
	out[2] = p->setting;
	out[3] = p->requested;
	out[4] = (uint8_t)((p->basis & 3u) | (p->changing ? 0x04u : 0u) |
			   (p->fault ? 0x08u : 0u) | (p->override ? 0x10u : 0u) |
			   (p->at_fallback ? 0x20u : 0u) |
			   (p->request_present ? 0x40u : 0u) |
			   (p->locked ? 0x80u : 0u));
	out[5] = (uint8_t)((p->last_state & 0x0Fu) |
			   (uint8_t)((p->last_slot & 0x0Fu) << 4));
	out[6] = p->decision_reason;
	out[7] = 0xFF;
}

int radiant_act_susp_page1_decode(const uint8_t in[8],
				  struct radiant_act_susp_page1 *p)
{
	if (in[0] != RADIANT_ACT_PAGE_STATE) {
		return -EINVAL;
	}
	p->seq = in[1] & 0x0Fu;
	p->mode = in[1] >> 4;
	p->setting = in[2];
	p->requested = in[3];
	p->basis = in[4] & 3u;
	p->changing = (in[4] & 0x04u) != 0u;
	p->fault = (in[4] & 0x08u) != 0u;
	p->override = (in[4] & 0x10u) != 0u;
	p->at_fallback = (in[4] & 0x20u) != 0u;
	p->request_present = (in[4] & 0x40u) != 0u;
	p->locked = (in[4] & 0x80u) != 0u;
	p->last_state = in[5] & 0x0Fu;
	p->last_slot = in[5] >> 4;
	p->decision_reason = in[6];
	return 0;
}

void radiant_act_susp_page1_now(struct radiant_act_core *c,
				struct radiant_act_susp_page1 *p)
{
	struct radiant_act_susp *s = susp_of(c);

	radiant_act_last(c, &p->last_state, &p->last_slot);
	p->seq = c->seq;
	p->mode = c->mode;
	p->setting = s->setting;
	p->requested = s->has_target ? s->target : 0xFFu;
	p->basis = ST(BASIS_ASSUMED);   /* no setting sensor */
	p->changing = s->has_target;
	p->fault = radiant_act_fault_bit(c);
	p->override = radiant_act_override_active(c);
	p->at_fallback = c->at_fallback;
	/* page 1 "request present": a requested change is outstanding (owner
	 * ruling 2026-12-19): set while a change is on its way, cleared at
	 * completion */
	p->request_present = s->has_target;
	p->locked = c->locked;
	p->decision_reason = c->decision_reason;
}

static void page1(struct radiant_act_core *c, uint8_t out[8])
{
	struct radiant_act_susp_page1 p;

	radiant_act_susp_page1_now(c, &p);
	radiant_act_susp_page1_encode(&p, out);
}

void radiant_act_susp_page2_encode(const struct radiant_act_susp_page2 *p,
				   uint8_t out[8])
{
	out[0] = 2;
	out[1] = p->seq & 0x0Fu;
	out[2] = p->t.pct;
	radiant_act_put_le(&out[3], p->t.travel, 2);
	radiant_act_put_le(&out[5], p->t.total, 2);
	out[7] = 0xFF;
}

int radiant_act_susp_page2_decode(const uint8_t in[8],
				  struct radiant_act_susp_page2 *p)
{
	if (in[0] != 2u) {
		return -EINVAL;
	}
	p->seq = in[1] & 0x0Fu;
	p->t.pct = in[2];
	p->t.travel = (uint16_t)radiant_act_get_le(&in[3], 2);
	p->t.total = (uint16_t)radiant_act_get_le(&in[5], 2);
	return 0;
}

/* Suspension.travel_fields: % of total, floored, at most 100. */
static void travel_now(const struct radiant_act_susp *s,
		       struct radiant_act_susp_travel *t)
{
	uint16_t total = s->cfg.total_travel;
	uint16_t in_use = s->travel_in_use;

	t->travel = in_use;
	t->total = total;
	if (in_use == RADIANT_ACT_SUSP_TRAVEL_UNKNOWN || total == 0u ||
	    total == RADIANT_ACT_SUSP_TRAVEL_UNKNOWN) {
		t->pct = 0xFF;
	} else {
		uint32_t pct = (uint32_t)in_use * 100u / total;

		t->pct = pct > 100u ? 100u : (uint8_t)pct;
	}
}

static bool kind_page(struct radiant_act_core *c, uint8_t page, uint8_t out[8])
{
	struct radiant_act_susp *s = susp_of(c);
	struct radiant_act_susp_page2 p2;

	if (page != 2u || !s->cfg.travel) {
		return false;
	}
	p2.seq = c->seq;
	travel_now(s, &p2.t);
	radiant_act_susp_page2_encode(&p2, out);
	return true;
}

/* The dropper's share: page 2 one message in 8 (with the travel sensor). */
static uint8_t rotation(struct radiant_act_core *c, uint32_t n)
{
	return susp_of(c)->cfg.travel && n % 8u == 4u ? 2u : 1u;
}

/* ── Suspension Data (25.5) ─────────────────────────────────────────────── */

int radiant_act_susp_data_encode(const struct radiant_act_susp_data *d,
				 uint8_t *out, size_t cap)
{
	size_t n = RADIANT_ACT_SUSP_DATA_LEN;

	if ((d->flags & ~RADIANT_ACT_SUSP_DATA_F_TRAVEL) != 0u) {
		return -EINVAL;
	}
	if (d->flags & RADIANT_ACT_SUSP_DATA_F_TRAVEL) {
		n += 5u;
	}
	if (cap < n) {
		return -EINVAL;
	}
	radiant_act_put_le(out, d->flags, 2);
	out[2] = d->mode;
	out[3] = d->setting;
	out[4] = d->requested;
	out[5] = d->status;
	out[6] = d->last_procedure;
	out[7] = d->decision_reason;
	if (d->flags & RADIANT_ACT_SUSP_DATA_F_TRAVEL) {
		out[8] = d->t.pct;
		radiant_act_put_le(&out[9], d->t.travel, 2);
		radiant_act_put_le(&out[11], d->t.total, 2);
	}
	return (int)n;
}

int radiant_act_susp_data_decode(const uint8_t *in, size_t len,
				 struct radiant_act_susp_data *d)
{
	if (len < RADIANT_ACT_SUSP_DATA_LEN) {
		return -EINVAL;
	}
	memset(d, 0, sizeof(*d));
	d->flags = (uint16_t)radiant_act_get_le(in, 2);
	d->mode = in[2];
	d->setting = in[3];
	d->requested = in[4];
	d->status = in[5];
	d->last_procedure = in[6];
	d->decision_reason = in[7];
	d->t.pct = 0xFF;
	d->t.travel = RADIANT_ACT_SUSP_TRAVEL_UNKNOWN;
	d->t.total = RADIANT_ACT_SUSP_TRAVEL_UNKNOWN;
	if (d->flags & RADIANT_ACT_SUSP_DATA_F_TRAVEL) {
		if (len < RADIANT_ACT_SUSP_DATA_LEN + 5u) {
			return -EINVAL;
		}
		d->t.pct = in[8];
		d->t.travel = (uint16_t)radiant_act_get_le(&in[9], 2);
		d->t.total = (uint16_t)radiant_act_get_le(&in[11], 2);
	}
	return 0;
}

int radiant_act_susp_data(struct radiant_act_core *c, uint8_t *out, size_t cap)
{
	struct radiant_act_susp *s = susp_of(c);
	uint8_t p1[8];
	struct radiant_act_susp_data d;

	page1(c, p1);
	memset(&d, 0, sizeof(d));
	d.flags = s->cfg.travel ? RADIANT_ACT_SUSP_DATA_F_TRAVEL : 0u;
	d.mode = c->mode;
	d.setting = p1[2];
	d.requested = p1[3];
	d.status = p1[4];
	d.last_procedure = p1[5];
	d.decision_reason = c->decision_reason;
	if (s->cfg.travel) {
		travel_now(s, &d.t);
	}
	return radiant_act_susp_data_encode(&d, out, cap);
}

/* ── Declarations (25.1) ────────────────────────────────────────────────── */

void radiant_act_susp_decl16_encode(uint8_t type, uint8_t nsettings,
				    uint8_t power_loss, bool fallback_hold,
				    uint8_t fallback_setting,
				    uint16_t total_travel, uint8_t out[8])
{
	uint8_t v[6] = { type, nsettings,
			 (uint8_t)((power_loss & 3u) | (fallback_hold ? 4u : 0u)),
			 fallback_setting, 0, 0 };

	radiant_act_put_le(&v[4], total_travel, 2);
	radiant_act_p57_encode(RADIANT_ACT_SUSP_DECL_ELEMENT, v, sizeof(v), out);
}

int radiant_act_susp_decl16_decode(const uint8_t in[8], uint8_t *type,
				   uint8_t *nsettings, uint8_t *power_loss,
				   bool *fallback_hold, uint8_t *fallback_setting,
				   uint16_t *total_travel)
{
	if (in[0] != RADIANT_ACT_PAGE_DECLARATION ||
	    in[1] != RADIANT_ACT_SUSP_DECL_ELEMENT) {
		return -EINVAL;
	}
	*type = in[2];
	*nsettings = in[3];
	*power_loss = in[4] & 3u;
	*fallback_hold = (in[4] & 4u) != 0u;
	*fallback_setting = in[5];
	*total_travel = (uint16_t)radiant_act_get_le(&in[6], 2);
	return 0;
}

void radiant_act_susp_decl18_encode(uint8_t index, uint8_t count,
				    uint8_t semantic, uint8_t rank,
				    uint8_t out[8])
{
	uint8_t v[4] = { index, count, semantic, rank };

	radiant_act_p57_encode(RADIANT_ACT_SUSP_DECL_SETTING, v, sizeof(v), out);
}

int radiant_act_susp_decl18_decode(const uint8_t in[8], uint8_t *index,
				   uint8_t *count, uint8_t *semantic,
				   uint8_t *rank)
{
	if (in[0] != RADIANT_ACT_PAGE_DECLARATION ||
	    in[1] != RADIANT_ACT_SUSP_DECL_SETTING) {
		return -EINVAL;
	}
	*index = in[2];
	*count = in[3];
	*semantic = in[4];
	*rank = in[5];
	return 0;
}

static bool declaration(struct radiant_act_core *c, uint8_t i, uint8_t out[8])
{
	const struct radiant_act_susp_config *sc = &susp_of(c)->cfg;

	if (i == 0u) {
		radiant_act_susp_decl16_encode(sc->element_type, sc->nsettings,
					       sc->power_loss, sc->fallback_hold,
					       sc->fallback_setting,
					       sc->total_travel, out);
		return true;
	}
	if (i == 1u) {
		uint8_t v[5] = { sc->wake_sources, sc->awake_10s,
				 sc->keepalive_10ms, sc->max_waiting,
				 sc->standby_5ms };

		radiant_act_p57_encode(RADIANT_ACT_SUSP_DECL_WAKE, v, sizeof(v),
				       out);
		return true;
	}
	i = (uint8_t)(i - 2u);
	if (i >= sc->nsettings) {
		return false;
	}
	radiant_act_susp_decl18_encode(i, sc->nsettings, sc->settings[i].semantic,
				       sc->settings[i].rank, out);
	return true;
}

/* ── Control Point bodies ───────────────────────────────────────────────── */

size_t radiant_act_susp_set_position_body(uint8_t semantic, uint8_t reason,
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

size_t radiant_act_susp_step_body(uint8_t request_sequence, int8_t steps,
				  uint8_t reason, uint8_t out[4])
{
	out[0] = OP(STEP);
	out[1] = request_sequence;
	out[2] = (uint8_t)steps;
	if (reason == 0xFFu) {
		return 3;
	}
	out[3] = reason;
	return 4;
}

size_t radiant_act_susp_toggle_body(uint8_t request_sequence, uint8_t reason,
				    uint8_t out[3])
{
	out[0] = OP(TOGGLE);
	out[1] = request_sequence;
	if (reason == 0xFFu) {
		return 2;
	}
	out[2] = reason;
	return 3;
}

/* ── The kind ───────────────────────────────────────────────────────────── */

#define PD_SUSP (RADIANT_ACT_PD_WRITABLE | RADIANT_ACT_PD_STATIONARY | \
		 RADIANT_ACT_PD_PERSISTS | RADIANT_ACT_PD_HAS_MIN | \
		 RADIANT_ACT_PD_HAS_MAX | RADIANT_ACT_PD_HAS_DEF)

static const struct radiant_act_param_def susp_params[] = {
	{ RADIANT_ACT_SUSP_P_TOGGLE, RADIANT_ACT_T_U8, RADIANT_ACT_U_NONE,
	  PD_SUSP, RADIANT_ACT_SETCLS_CONFIG, 0, 1, 0, 0xFC, 0,
	  RADIANT_ACT_SUSP_FIRM, "toggle setting", NULL },
};

static const uint8_t susp_teach[][2] = {
	{ RADIANT_ACT_A_STEP, 1 },      /* firmer */
	{ RADIANT_ACT_A_STEP, 0xFF },   /* softer */
	{ RADIANT_ACT_A_TOGGLE, 0xFF }, /* toggle */
};

const struct radiant_act_kind_ops radiant_act_susp_ops = {
	.params = susp_params,
	.nparams = 1,
	.teach_list = susp_teach,
	.nteach = 3,
	.validate = validate,
	.handle = handle,
	.action = action,
	.default_action = default_action,
	.stop_motion = stop_motion,
	.motion_survives = motion_survives,
	.stop_default = stop_default,
	.stop_as = stop_as,
	.fallback = fallback,
	.on_drop_procedures = drop_procedures,
	.tick = tick,
	.page1 = page1,
	.kind_page = kind_page,
	.rotation = rotation,
	.declaration = declaration,
};
