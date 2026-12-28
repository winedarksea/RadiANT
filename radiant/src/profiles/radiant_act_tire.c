/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_tire.c - the Tire Pressure Actuator kind on radiant_act_core
 * (docs/radiant-future-components.md section 5). See radiant_act_tire.h.
 *
 * Provenance: this project's own specification. The reference model is
 * tools/ant_component.py, class Tire; each function names the model's
 * method it ports, and tools/ec_kind_parity.py tire checks the two against
 * each other byte for byte. Points the owner has not ruled on follow the
 * model and are marked OWNER-PENDING; the owner's rulings name their date.
 *
 * The pressure is a double, as the model's float: every expression keeps
 * the model's order of operations, and the roundings the model does with
 * Python's round() (half to even), int() (towards zero) and // are done
 * here without libm.
 */
#include <errno.h>
#include <string.h>

#include <radiant/radiant_act_tire.h>

#define ST(x)  RADIANT_ACT_##x
#define R(x)   RADIANT_ACT_R_##x
#define P(x)   RADIANT_ACT_TIRE_P_##x

#define NO_PROC RADIANT_ACT_NO_PROC

/* ── Arithmetic as the model's ──────────────────────────────────────────── */

static double dabs(double x)
{
	return x < 0.0 ? -x : x;
}

/* math.floor for |x| < 2^62 */
static int64_t floor_i(double x)
{
	int64_t i = (int64_t)x;

	if ((double)i > x) {
		i--;
	}
	return i;
}

/* Python's round(x): half to even. */
static int64_t round_even(double x)
{
	int64_t f = floor_i(x);
	double d = x - (double)f;

	if (d > 0.5) {
		return f + 1;
	}
	if (d < 0.5) {
		return f;
	}
	return (f & 1) != 0 ? f + 1 : f;
}

/* -(-ms // 1000) for ms >= 0: the exact ceiling of ms / 1000. */
static int64_t ceil_s(double ms)
{
	int64_t k = (int64_t)(ms / 1000.0);

	while (k > 0 && (double)k * 1000.0 > ms) {
		k--;
	}
	while ((double)(k + 1) * 1000.0 <= ms) {
		k++;
	}
	return (double)k * 1000.0 < ms ? k + 1 : k;
}

/* _remaining_s */
static uint8_t remaining_s(double ms)
{
	int64_t s = ceil_s(ms);

	return (uint8_t)(s > 0xFC ? 0xFC : s);
}

static struct radiant_act_tire *T(const struct radiant_act_core *c)
{
	return (struct radiant_act_tire *)c->kind_state;
}

/* An event's pressure: uint16 hPa inside 0-0xFFFC (the model's _u16). */
static void put_u16(uint8_t out[2], double v)
{
	int64_t p = round_even(v);

	p = p < 0 ? 0 : (p > 0xFFFC ? 0xFFFC : p);
	radiant_act_put_le(out, (uint64_t)p, 2);
}

static double inflate_rate(const struct radiant_act_tire *t)
{
	return (double)t->cfg.inflate_rate / 10.0;
}

static double deflate_rate(const struct radiant_act_tire *t)
{
	return (double)t->cfg.deflate_rate / 10.0;
}

/* params.get(pid) or dflt (the model's `or`: an unset or zero value takes
 * the default) */
static int64_t param_or(const struct radiant_act_core *c, uint8_t pid,
			int64_t dflt)
{
	int64_t v;

	return radiant_act_param(c, pid, &v) && v != 0 ? v : dflt;
}

/* ── Configuration ──────────────────────────────────────────────────────── */

void radiant_act_tire_defaults(struct radiant_act_tire_config *tc)
{
	memset(tc, 0, sizeof(*tc));
	tc->inflate = true;
	tc->deflate = true;
	tc->source = RADIANT_ACT_TIRE_SRC_ELECTRIC_PUMP;
	tc->hw_floor = 500;
	tc->hw_ceiling = 8000;
	tc->resolution = 10;
	tc->inflate_rate = 200;
	tc->deflate_rate = 500;
	tc->min_wheel_speed = 0xFD;
	tc->static_only = false;
	tc->settle_ms = 0xFFFD;
	tc->pressure = 3000;
	tc->has_lock = false;
	tc->accuracy_fixed = 20;
	tc->accuracy_pct = 0xFD;
	tc->quality_resolution = 10;
	tc->min_tolerance = 20;
	tc->inflate_per_km = 100;
	tc->position = 0;
	tc->leak_effort_s = 120;
}

int radiant_act_tire_reference(struct radiant_act_tire_config *tc,
			       uint8_t device)
{
	radiant_act_tire_defaults(tc);
	tc->simulated_sensor = true; /* a reference device simulates its sensor */
	switch (device) {
	case 5: /* "tire-reservoir" */
		tc->source = RADIANT_ACT_TIRE_SRC_RESERVOIR;
		tc->static_only = true;
		tc->settle_ms = 2000;
		tc->pressure = 3000;
		tc->inflate_rate = 1000;
		tc->deflate_rate = 2000;
		tc->position = 0x0101; /* scheme 1 wheel, 1 centre front */
		return 0;
	case 6: /* "tire-wheel-pump" */
		tc->source = RADIANT_ACT_TIRE_SRC_WHEEL_PUMP;
		tc->deflate = false;
		tc->min_wheel_speed = 30;
		tc->pressure = 2500;
		tc->inflate_rate = 200;
		tc->position = 0x0201; /* scheme 1 wheel, 2 centre rear */
		return 0;
	case 7: /* "tire-deflate-vent" */
		tc->source = RADIANT_ACT_TIRE_SRC_OTHER;
		tc->inflate = false;
		tc->pressure = 3500;
		tc->deflate_rate = 500;
		tc->position = 0x0101; /* scheme 1 wheel, 1 centre front */
		return 0;
	default:
		return -EINVAL;
	}
}

/* Page 4 and bit 19 (5.9, 5.10): an inflating device whose source is a
 * refillable reservoir or a single-use cartridge (review 15: the cartridge
 * was left out). Tire.has_reservoir_page. */
static bool has_reservoir_page(const struct radiant_act_tire_config *tc)
{
	return tc->inflate && (tc->source == RADIANT_ACT_TIRE_SRC_RESERVOIR ||
			       tc->source == RADIANT_ACT_TIRE_SRC_CARTRIDGE);
}

void radiant_act_tire_configure(const struct radiant_act_tire_config *tc,
				struct radiant_act_config *cfg)
{
	/* Tire.default_features */
	cfg->features = RADIANT_ACT_FB_PARAMETERS | RADIANT_ACT_FB_HISTORY |
			RADIANT_ACT_FB_POSITION_SENSING | RADIANT_ACT_TIRE_FB_STEPS;
	if (tc->inflate) {
		cfg->features |= RADIANT_ACT_TIRE_FB_INFLATE |
				 RADIANT_ACT_TIRE_FB_MAINTAIN;
	}
	if (tc->deflate) {
		cfg->features |= RADIANT_ACT_TIRE_FB_DEFLATE;
	}
	if (has_reservoir_page(tc)) {
		cfg->features |= RADIANT_ACT_TIRE_FB_RESERVOIR;
	}
	if (tc->has_lock) {
		cfg->features |= RADIANT_ACT_TIRE_FB_LOCK;
	}
	/* Tire.modes: Manual, Maintain, Service (Maintain is refused by
	 * validate on a device that cannot inflate) */
	cfg->modes = (uint16_t)((1u << ST(MODE_MANUAL)) |
				(1u << RADIANT_ACT_TIRE_MAINTAIN) |
				(1u << ST(MODE_SERVICE)));
	cfg->has_lock = tc->has_lock;
	cfg->moving = true;
	cfg->latency_radiant = ST(LATENCY_D);
	cfg->latency_ble = ST(LATENCY_D);
	cfg->position = tc->position;
	/* Tire.motion_ops (HOLD, STEP, APPLY_PRESET) and kind_ops (0x10) */
	cfg->motion_ops_00 = (uint16_t)(1u << RADIANT_ACT_OP_APPLY_PRESET);
	cfg->motion_ops_20 = (uint16_t)((1u << (RADIANT_ACT_OP_HOLD - 0x20u)) |
					(1u << (RADIANT_ACT_OP_STEP - 0x20u)));
	cfg->kind_ops = 1u << (RADIANT_ACT_OP_TIRE_SET_PRESSURE - 0x10u);
}

void radiant_act_tire_init(struct radiant_act_tire *t,
			   const struct radiant_act_tire_config *tc,
			   radiant_act_ms_t now)
{
	memset(t, 0, sizeof(*t));
	t->cfg = *tc;
	/* declaration 18's resolution is the one targets are taken at */
	t->cfg.quality_resolution =
		tc->resolution > 0xFFu ? 0xFFu : (uint8_t)tc->resolution;
	if (tc->simulated_sensor) {
		/* the simulation's first reading */
		t->pressure = (double)tc->pressure;
		t->measured_t = now;
		t->valid = true;
		t->verified = t->pressure;
		t->verified_t = now;
		t->last_valid = t->pressure;
		t->has_last_valid = true;
	} else {
		/* no reading yet (5.8 rule 7): nothing invented; the ages
		 * saturate until radiant_act_tire_measure() */
		t->measured_t = now - RADIANT_ACT_TIRE_NO_READING_MS;
		t->verified_t = now - RADIANT_ACT_TIRE_NO_READING_MS;
	}
	t->rest_t = now;
	t->level = 100;
	t->reservoir_pressure = 20000;
	t->cartridges = 0xFF;
	t->capacity = 0xFFFF;
	t->ch_proc = NO_PROC;
}

/* ── Parameters (5.14; the model's KIND_PARAMS[KIND_TIRE]) ──────────────── */

#define PD_W   (RADIANT_ACT_PD_WRITABLE | RADIANT_ACT_PD_PERSISTS | \
		RADIANT_ACT_PD_HAS_MIN | RADIANT_ACT_PD_HAS_MAX)
#define PD_WS  (PD_W | RADIANT_ACT_PD_STATIONARY)
#define PD_WD  (PD_W | RADIANT_ACT_PD_HAS_DEF)
#define PD_WSD (PD_WS | RADIANT_ACT_PD_HAS_DEF)

static const struct radiant_act_param_def tire_params[] = {
	{ 16, RADIANT_ACT_T_U16, RADIANT_ACT_TIRE_U_HPA, PD_WS,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 0, 0xFFFC, 0, 0,
	  "installation floor", NULL },
	{ 17, RADIANT_ACT_T_U16, RADIANT_ACT_TIRE_U_HPA, PD_WS,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 0, 0xFFFC, 0, 0,
	  "installation ceiling", NULL },
	{ 18, RADIANT_ACT_T_U16, RADIANT_ACT_TIRE_U_HPA, PD_WS,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 0, 0xFFFC, 0, 0,
	  "operating floor", NULL },
	{ 19, RADIANT_ACT_T_U16, RADIANT_ACT_TIRE_U_HPA, PD_WS,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 0, 0xFFFC, 0, 0,
	  "operating ceiling", NULL },
	{ 20, RADIANT_ACT_T_U16, RADIANT_ACT_TIRE_U_HPA, PD_WD,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 1, 2000, 0, 100, "step up", NULL },
	{ 21, RADIANT_ACT_T_U16, RADIANT_ACT_TIRE_U_HPA, PD_WD,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 1, 2000, 0, 100, "step down",
	  NULL },
	{ 22, RADIANT_ACT_T_U16, RADIANT_ACT_TIRE_U_HPA, PD_WSD,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 1, 1000, 0, 50, "tolerance", NULL },
	{ 23, RADIANT_ACT_T_U8, RADIANT_ACT_U_S, PD_WD,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 1, 1, 250, 0, 10, "step basis age",
	  NULL },
	{ 24, RADIANT_ACT_T_U16, RADIANT_ACT_TIRE_U_HPA, PD_WSD,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 1, 0xFFFC, 0, 2000,
	  "max change per command", NULL },
	{ 25, RADIANT_ACT_T_U16, RADIANT_ACT_U_S, PD_WSD,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 0, 0xFFFC, 0, 0, "execution limit",
	  NULL },
	{ 26, RADIANT_ACT_T_U16, RADIANT_ACT_TIRE_U_HPA, PD_WSD,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 1, 1000, 0, 50, "maintain band",
	  NULL },
	{ 27, RADIANT_ACT_T_S16, RADIANT_ACT_U_NONE, PD_WSD,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 1, 0x7FFF, 0, 1000, "leak threshold",
	  NULL },
	{ 28, RADIANT_ACT_T_S16, RADIANT_ACT_TIRE_U_01HPA_S, PD_WSD,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 0, 0x7FFF, 0, 0, "deflation ceiling",
	  NULL },
	{ 29, RADIANT_ACT_T_U16, RADIANT_ACT_TIRE_U_HPA,
	  PD_W | RADIANT_ACT_PD_LIST, RADIANT_ACT_SETCLS_CONFIG,
	  RADIANT_ACT_TIRE_PRESETS, 2, 0, 0xFFFC, 0, 0, "preset pressure",
	  NULL },
};

#define NPARAMS (sizeof(tire_params) / sizeof(tire_params[0]))

int radiant_act_tire_set_param(struct radiant_act_core *c, uint8_t pid,
			       int64_t value, bool present)
{
	/* the core's storage index of a kind parameter: 10 + its index in
	 * the kind's table (radiant_act_core.c param_slot) */
	for (uint8_t i = 0; i < NPARAMS; i++) {
		if (tire_params[i].pid != pid ||
		    (tire_params[i].flags & RADIANT_ACT_PD_LIST)) {
			continue;
		}
		if (present) {
			c->params[10u + i] = value;
			c->params_set |= 1u << (10u + i);
		} else {
			c->params_set &= ~(1u << (10u + i));
		}
		return 0;
	}
	return -EINVAL;
}

static bool param_get(const struct radiant_act_core *c, uint8_t pid,
		      int64_t *v)
{
	return radiant_act_param(c, pid, v);
}

/* Tire.limits */
bool radiant_act_tire_limits(const struct radiant_act_core *c, int64_t *lo,
			     int64_t *hi)
{
	const struct radiant_act_tire *t = T(c);
	int64_t a;
	int64_t b;
	int64_t v;

	if (!param_get(c, P(INST_FLOOR), &a) ||
	    !param_get(c, P(INST_CEILING), &b)) {
		return false;
	}
	a = a > t->cfg.hw_floor ? a : t->cfg.hw_floor;
	b = b < t->cfg.hw_ceiling ? b : t->cfg.hw_ceiling;
	if (param_get(c, P(OP_FLOOR), &v) && v > a) {
		a = v;
	}
	if (param_get(c, P(OP_CEILING), &v) && v < b) {
		b = v;
	}
	*lo = a;
	*hi = b;
	return true;
}

/* Tire.validate_parameter: installation limits inside the hardware's,
 * operating limits inside the installation's (5.4). */
static bool validate_parameter(struct radiant_act_core *c, uint8_t pid,
			       int64_t value, uint8_t *state, uint8_t *reason)
{
	const struct radiant_act_tire *t = T(c);
	int64_t lo;
	int64_t hi;
	bool has_lo = param_get(c, P(INST_FLOOR), &lo);
	bool has_hi = param_get(c, P(INST_CEILING), &hi);

	*state = ST(REJECTED);
	*reason = R(OUT_OF_RANGE);
	if (pid == P(INST_FLOOR)) {
		lo = value;
		has_lo = true;
	} else if (pid == P(INST_CEILING)) {
		hi = value;
		has_hi = true;
	}
	if ((pid == P(INST_FLOOR) || pid == P(INST_CEILING)) &&
	    (value < t->cfg.hw_floor || value > t->cfg.hw_ceiling)) {
		return true;
	}
	if ((pid == P(OP_FLOOR) || pid == P(OP_CEILING)) &&
	    (!has_lo || !has_hi || value < lo || value > hi)) {
		return true;
	}
	if (has_lo && has_hi && lo > hi) {
		return true;
	}
	/* 5.3: a tolerance below the declared minimum is refused */
	if (pid == P(TOLERANCE) && value < (int64_t)t->cfg.min_tolerance) {
		return true;
	}
	/* 5.8 rule 4: the declared communication-loss behaviour is Hold */
	if (pid == RADIANT_ACT_P_COMM_LOSS_BEHAVIOUR &&
	    value != RADIANT_ACT_COMM_HOLD) {
		*reason = R(NOT_SUPPORTED);
		return true;
	}
	return false;
}

/* 5.4, 5.8 rules 2 and 3: a target inside the effective limits and at most
 * the maximum change from `from`, whoever set it; false otherwise (also
 * with the installation limits not set). */
static bool target_allowed(const struct radiant_act_core *c, double target,
			   double from)
{
	int64_t lo;
	int64_t hi;

	if (!radiant_act_tire_limits(c, &lo, &hi)) {
		return false;
	}
	return target >= (double)lo && target <= (double)hi &&
	       dabs(target - from) <= (double)param_or(c, P(MAX_CHANGE), 0xFFFC);
}

static void list_param(struct radiant_act_core *c, uint8_t pid, uint8_t index,
		       uint8_t *out, uint8_t len)
{
	const struct radiant_act_tire *t = T(c);

	if (pid != P(PRESETS) || len < 2u) {
		return;
	}
	if (index < RADIANT_ACT_TIRE_PRESETS && ((t->preset_set >> index) & 1u)) {
		radiant_act_put_le(out, t->preset[index], 2);
	} else {
		out[0] = 0xFF;
		out[1] = 0xFF;
	}
}

static void set_list_param(struct radiant_act_core *c, uint8_t pid,
			   uint8_t index, uint64_t value)
{
	struct radiant_act_tire *t = T(c);

	if (pid == P(PRESETS) && index < RADIANT_ACT_TIRE_PRESETS) {
		t->preset[index] = (uint16_t)value;
		t->preset_set |= (uint16_t)(1u << index);
	}
}

/* ── Measurement ────────────────────────────────────────────────────────── */

/* Tire.fresh */
static bool fresh(const struct radiant_act_core *c)
{
	const struct radiant_act_tire *t = T(c);
	double age = 1000.0 * (double)param_or(c, P(STEP_AGE), 10);

	return t->valid && (double)(c->now - t->measured_t) <= age;
}

static int64_t tolerance(const struct radiant_act_core *c)
{
	return param_or(c, P(TOLERANCE), 50);
}

static void verify(struct radiant_act_core *c)
{
	struct radiant_act_tire *t = T(c);

	t->verified = t->pressure;
	t->verified_t = c->now;
}

/* ── The change in progress (the motion's proc.data) ────────────────────── */

static bool is_change(const struct radiant_act_core *c,
		      const struct radiant_act_proc *p)
{
	const struct radiant_act_tire *t = T(c);

	return p != NULL && t->ch_proc != NO_PROC &&
	       &c->procs[t->ch_proc] == p && p->serial == t->ch_serial;
}

static void change_begin(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_tire *t = T(c);

	t->ch_proc = radiant_act_proc_index(c, p);
	t->ch_serial = p->serial;
	t->ch_has_prev = false;
	t->ch_start = t->pressure;
	t->ch_has_t_run = false;
	t->ch_has_settled = false;
	t->ch_has_leak_t = false;
}

/* Tire._rest: after a failed or expired change or Maintain top-up the tire
 * rests where it is (owner ruling 2026-12-19, FC 5.6): no target, so
 * nothing restores an older one and Maintain never retries on its own; a
 * new command sets the next. A low battery is HOLD's rule instead
 * (on_low_battery: the target becomes the pressure). */
static void rest(struct radiant_act_tire *t)
{
	t->has_target = false;
	t->target_set = false;
	t->settling = false;
}

/* Tire._rest_at: a stop makes `pressure` the target. A reading taken while
 * air flowed, or before it settled, is off; the target then follows the
 * readings to the first one at rest (radiant_act_tire_measure). */
static void rest_at(struct radiant_act_tire *t, double pressure)
{
	t->has_target = true;
	t->target = (int32_t)round_even(pressure);
	t->settling = t->measured_t < t->rest_t;
}

/* Tire._fail: a change or a Maintain top-up that fails rests (rest). */
static void fail(struct radiant_act_core *c, struct radiant_act_proc *p,
		 uint8_t reason)
{
	struct radiant_act_tire *t = T(c);

	if (is_change(c, p)) {
		t->ch_has_prev = false;
	}
	rest(t);
	radiant_act_set(c, p, ST(FAILED), reason, -1, -1);
}

/* Tire._set: a change that never started and ends expired or blocked rests
 * where the tire is (rest): no target is put back. After one that ran, the
 * air settles (a simulated sensor's reading is exact at once). */
static void on_set(struct radiant_act_core *c, struct radiant_act_proc *p,
		   bool was_terminal)
{
	struct radiant_act_tire *t = T(c);

	(void)was_terminal;
	if (is_change(c, p) && t->ch_has_t_run && !t->cfg.simulated_sensor) {
		t->rest_t = c->now + (t->cfg.settle_ms < 0xFFFDu
					      ? t->cfg.settle_ms
					      : RADIANT_ACT_TIRE_SETTLE_MS);
	}
	if ((p->state == ST(EXPIRED) || p->state == ST(BLOCKED)) &&
	    is_change(c, p) && t->ch_has_prev && !t->ch_has_t_run) {
		t->ch_has_prev = false;
		rest(t);
	}
}

/* Tire._progress */
static uint8_t progress(const struct radiant_act_core *c)
{
	const struct radiant_act_tire *t = T(c);
	double span = dabs((double)t->target - t->ch_start);
	int64_t v;

	if (span == 0.0) {
		return 100;
	}
	v = (int64_t)(100.0 * dabs(t->pressure - t->ch_start) / span);
	return (uint8_t)(v < 0 ? 0 : (v > 100 ? 100 : v));
}

/* Tire._remaining */
static uint8_t remaining(const struct radiant_act_core *c)
{
	const struct radiant_act_tire *t = T(c);
	double rate = (double)t->target > t->pressure ? inflate_rate(t)
						       : deflate_rate(t);

	return remaining_s(1000.0 * dabs((double)t->target - t->pressure) /
			   rate);
}

/* Tire._execution_limit_ms */
static double execution_limit_ms(const struct radiant_act_core *c)
{
	const struct radiant_act_tire *t = T(c);
	int64_t limit = param_or(c, P(EXEC_LIMIT), 0);
	double rate;

	if (limit != 0) {
		return 1000.0 * (double)limit;
	}
	rate = (double)t->target > t->ch_start ? inflate_rate(t)
					       : deflate_rate(t);
	return 2000.0 * dabs((double)t->target - t->ch_start) / rate + 10000.0;
}

/* Tire._advance_state: false while the change cannot run. */
static bool advance_state(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_tire *t = T(c);

	/* 5.8 rule 8: waiting is not failing */
	if (t->cfg.source == RADIANT_ACT_TIRE_SRC_WHEEL_PUMP &&
	    (double)t->target > t->pressure &&
	    t->wheel_speed < t->cfg.min_wheel_speed) {
		if (p->state != ST(PENDING) || p->reason != R(WAIT_WHEEL_SPEED)) {
			radiant_act_set(c, p, ST(PENDING), R(WAIT_WHEEL_SPEED), -1,
					-1);
		}
		return false;
	}
	/* 2.7: a pause to cool, valves closed */
	if (t->too_hot) {
		uint8_t state = t->ch_has_t_run ? ST(EXECUTING) : ST(PENDING);

		if (p->state != state || p->reason != R(TOO_HOT)) {
			radiant_act_set(c, p, state, R(TOO_HOT), -1, -1);
		}
		return false;
	}
	if (p->state != ST(EXECUTING) || p->reason != R(NONE)) {
		if (!t->ch_has_t_run) {
			if (!fresh(c)) {       /* 5.8 rule 7, at the start */
				radiant_act_set(c, p, ST(BLOCKED),
						R(MEASUREMENT_STALE), -1, -1);
				return false;
			}
			t->ch_has_t_run = true;
			t->ch_t_run = c->now;
		}
		radiant_act_set(c, p, ST(EXECUTING), R(NONE), progress(c),
				remaining(c));
	}
	return true;
}

/* ── Commands (5.6) ─────────────────────────────────────────────────────── */

/* Tire._set_pressure: the order of checks of 5.6 (check 1, authentication
 * and role, is the core's). */
static void set_pressure(struct radiant_act_core *c, struct radiant_act_proc *p,
			 double target_in)
{
	struct radiant_act_tire *t = T(c);
	struct radiant_act_proc *old;
	int64_t lo;
	int64_t hi;
	int64_t target;
	bool prev_has_target;
	int32_t prev_target;
	bool prev_set;
	bool up;

	/* 2: installation limits set */
	if (!radiant_act_tire_limits(c, &lo, &hi)) {
		radiant_act_set(c, p, ST(BLOCKED), R(NOT_CONFIGURED), -1, -1);
		return;
	}
	/* taken at the nearest resolution step */
	target = round_even(target_in / (double)t->cfg.resolution) *
		 (int64_t)t->cfg.resolution;
	/* 3: inside the effective limits, never clamped; 5.8 rule 2, at most
	 * the maximum change per command */
	if (target < lo || target > hi) {
		uint8_t ev[4];

		/* 5.14 event 21: the target and the limit it crossed */
		put_u16(ev, (double)target);
		put_u16(&ev[2], (double)(target < lo ? lo : hi));
		(void)radiant_act_log_event(c, RADIANT_ACT_TIRE_EV_REFUSED_BY_LIMIT,
					    ev, 4);
		radiant_act_set(c, p, ST(REJECTED), R(OUT_OF_RANGE), -1, -1);
		return;
	}
	/* (from a valid pressure only: an invalid one is check 5's) */
	if (t->valid && dabs((double)target - t->pressure) >
	    (double)param_or(c, P(MAX_CHANGE), 0xFFFC)) {
		radiant_act_set(c, p, ST(REJECTED), R(OUT_OF_RANGE), -1, -1);
		return;
	}
	/* 4: lock, mode and battery */
	if (radiant_act_motion_gate(c, p, true, false, false)) {
		return;
	}
	/* 5: measurement valid and fresh */
	if (!fresh(c)) {
		radiant_act_set(c, p, ST(BLOCKED), R(MEASUREMENT_STALE), -1, -1);
		return;
	}
	/* 6: already within tolerance */
	if (dabs((double)target - t->pressure) <= (double)tolerance(c)) {
		radiant_act_supersede_motion(c, p);
		t->has_target = true;
		t->target = (int32_t)target;
		t->target_set = true;
		t->settling = false;
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return;
	}
	/* 7: direction */
	up = (double)target > t->pressure;
	if ((up && !t->cfg.inflate) || (!up && !t->cfg.deflate)) {
		radiant_act_set(c, p, ST(REJECTED), R(DIRECTION), -1, -1);
		return;
	}
	/* the target to put back if this change never starts or fails: a
	 * change superseded before it started passes on its own */
	old = radiant_act_motion(c);
	if (old != NULL && !radiant_act_proc_terminal(old) && is_change(c, old) &&
	    t->ch_has_prev && !t->ch_has_t_run) {
		prev_has_target = t->ch_prev_has_target;
		prev_target = t->ch_prev_target;
		prev_set = t->ch_prev_set;
	} else {
		prev_has_target = t->has_target;
		prev_target = t->target;
		prev_set = t->target_set;
	}
	radiant_act_supersede_motion(c, p);
	t->has_target = true;
	t->target = (int32_t)target;
	t->target_set = true;
	t->settling = false;
	change_begin(c, p);
	t->ch_has_prev = true;
	t->ch_prev_has_target = prev_has_target;
	t->ch_prev_target = prev_target;
	t->ch_prev_set = prev_set;
	t->changes++;
	(void)advance_state(c, p);
}

/* Tire.op_hold (and op_cancel, op_stop): close the valves; the target
 * becomes the last valid pressure (in Maintain, the setpoint), and after a
 * change the one the tire comes to rest at (rest_at). Always obeyed. */
static void hold(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_tire *t = T(c);
	struct radiant_act_proc *m = radiant_act_motion(c);

	if (m != NULL && !radiant_act_proc_terminal(m)) {
		radiant_act_set(c, m, ST(CANCELLED), R(NONE), -1, -1);
	}
	/* 5.6: the last valid pressure */
	if (t->valid) {
		rest_at(t, t->pressure);
	} else if (t->has_last_valid) {
		rest_at(t, t->last_valid);
	}
	radiant_act_done(c, p, ST(BASIS_MEASURED));
}

/* Tire.do_step: what STEP steps from (5.6). */
static void step(struct radiant_act_core *c, struct radiant_act_proc *p,
		 int32_t n)
{
	struct radiant_act_tire *t = T(c);
	struct radiant_act_proc *m = radiant_act_motion(c);
	bool running = m != NULL && (m->state == ST(PENDING) ||
				     m->state == ST(EXECUTING) ||
				     m->state == ST(ACCEPTED));
	double base;
	int64_t size;

	if ((c->mode == RADIANT_ACT_TIRE_MAINTAIN && t->has_target) || running) {
		base = (double)t->target;
	} else if (fresh(c)) {
		base = t->pressure;
	} else {
		radiant_act_set(c, p, ST(BLOCKED), R(MEASUREMENT_STALE), -1, -1);
		return;
	}
	size = n > 0 ? param_or(c, P(STEP_UP), 100)
		     : -param_or(c, P(STEP_DOWN), 100);
	if ((n > 0 && !t->cfg.inflate) || (n < 0 && !t->cfg.deflate)) {
		radiant_act_set(c, p, ST(REJECTED), R(DIRECTION), -1, -1);
		return;
	}
	set_pressure(c, p, base + (double)(size * (int64_t)(n < 0 ? -n : n)));
}

/* Tire.op_apply_preset */
static void apply_preset(struct radiant_act_core *c, struct radiant_act_proc *p,
			 int32_t index)
{
	struct radiant_act_tire *t = T(c);

	if (index < 0 || index >= (int32_t)RADIANT_ACT_TIRE_PRESETS ||
	    ((t->preset_set >> index) & 1u) == 0u) {
		radiant_act_set(c, p, ST(REJECTED), R(OUT_OF_RANGE), -1, -1);
		return;
	}
	set_pressure(c, p, (double)t->preset[index]);
}

#define PRESENT(p, i) ((((p)->f.present) >> (i)) & 1u)

static bool handle(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	switch (p->opcode) {
	case RADIANT_ACT_OP_TIRE_SET_PRESSURE:
		set_pressure(c, p, (double)(uint16_t)p->f.p[0]);
		return true;
	case RADIANT_ACT_OP_HOLD:
	case RADIANT_ACT_OP_CANCEL:
	case RADIANT_ACT_OP_STOP:
		/* CANCEL is HOLD in every mode (owner ruling 2026-12-17) */
		hold(c, p);
		return true;
	case RADIANT_ACT_OP_STEP:
		step(c, p, p->f.p[1]);
		return true;
	case RADIANT_ACT_OP_APPLY_PRESET:
		apply_preset(c, p, PRESENT(p, 0) ? p->f.p[0] : 0xFF);
		return true;
	default:
		return false;
	}
}

/* The Input class's actions (Component.run_action): a step, a preset, stop
 * (HOLD); the others are not supported. */
static bool action(struct radiant_act_core *c, struct radiant_act_proc *p,
		   uint8_t act, int32_t value)
{
	switch (act) {
	case RADIANT_ACT_A_STEP:
		step(c, p, value);
		return true;
	case RADIANT_ACT_A_PRESET:
		apply_preset(c, p, value);
		return true;
	case RADIANT_ACT_A_STOP:
		hold(c, p);
		return true;
	default:
		return false;
	}
}

/* Tire.validate_kind: Maintain needs a way to inflate. */
static bool validate(struct radiant_act_core *c, struct radiant_act_proc *p,
		     uint8_t *state, uint8_t *reason)
{
	if (p->opcode == RADIANT_ACT_OP_SET_MODE && PRESENT(p, 0) &&
	    p->f.p[0] == (int32_t)RADIANT_ACT_TIRE_MAINTAIN && !T(c)->cfg.inflate) {
		*state = ST(REJECTED);
		*reason = R(NOT_SUPPORTED);
		return true;
	}
	/* 5.14: STEP's n is +1 (up) or -1 (down) */
	if (p->opcode == RADIANT_ACT_OP_STEP && p->f.p[1] != 1 &&
	    p->f.p[1] != -1) {
		*state = ST(REJECTED);
		*reason = R(OUT_OF_RANGE);
		return true;
	}
	return false;
}

/* HOLD and CANCEL pass only check 1 (5.6): always obeyed. */
static bool override_exempt(struct radiant_act_core *c, uint8_t opcode)
{
	(void)c;
	return opcode == RADIANT_ACT_OP_HOLD || opcode == RADIANT_ACT_OP_CANCEL;
}

/* Tire.on_parameter: 5.14 event 22, the installation limits changed
 * (floor, ceiling; 0xFFFE one not set). */
static void on_parameter(struct radiant_act_core *c, uint8_t pid)
{
	uint8_t ev[4] = { 0xFE, 0xFF, 0xFE, 0xFF };
	int64_t v;

	if (pid != P(INST_FLOOR) && pid != P(INST_CEILING)) {
		return;
	}
	if (radiant_act_param(c, P(INST_FLOOR), &v)) {
		put_u16(ev, (double)v);
	}
	if (radiant_act_param(c, P(INST_CEILING), &v)) {
		put_u16(&ev[2], (double)v);
	}
	(void)radiant_act_log_event(c, RADIANT_ACT_TIRE_EV_LIMITS_CHANGED, ev, 4);
}

/* Tire.stop_motion: the common rule ended the change (the lock, a fault):
 * the tire rests where it is, as after a failed change (rest). */
static void stop_motion(struct radiant_act_core *c)
{
	struct radiant_act_tire *t = T(c);

	if (is_change(c, radiant_act_motion(c))) {
		t->ch_has_prev = false;
	}
	rest(t);
}

/* Tire.motion_survives: a low battery is the tire's own (on_low_battery,
 * 5.8 rule 5: it stops as HOLD does); the lock and a fault end the change.
 * Default for the least damage (owner ruling 2026-12-19): an inflation or a
 * deflation STOPS, since a change can run for seconds and a pressure held
 * is safe where one driven on through a fault (a leak, a pump) is not. */
static bool motion_survives(struct radiant_act_core *c,
			    const struct radiant_act_proc *p, uint8_t reason)
{
	(void)c;
	(void)p;
	return reason == R(BATTERY);
}

/* Tire.on_low_battery: 5.8 rule 5, stop as HOLD does, once when the
 * battery becomes low and again when it becomes critical (owner ruling 43).
 * A low battery is a warning (owner ruling 44): a later rider command may
 * override the HOLD (the motion gate refuses only at critical); Maintain's
 * own top-ups stay refused. */
static void on_low_battery(struct radiant_act_core *c)
{
	struct radiant_act_tire *t = T(c);
	struct radiant_act_proc *m = radiant_act_motion(c);

	if (m != NULL && !radiant_act_proc_terminal(m)) {
		radiant_act_set(c, m, ST(FAILED), R(BATTERY), -1, -1);
	}
	rest_at(t, t->pressure);
}

/* ── Time (Tire.tick_kind) ──────────────────────────────────────────────── */

static bool leak_fault_present(const struct radiant_act_core *c)
{
	for (uint8_t i = 0; i < c->nfaults; i++) {
		if (c->faults[i].part == RADIANT_ACT_TIRE_FAULT_LEAK_PART &&
		    c->faults[i].failure == RADIANT_ACT_TIRE_FAULT_LEAK_FAIL) {
			return true;
		}
	}
	return false;
}

static void raise_leak(struct radiant_act_core *c)
{
	struct radiant_act_tire *t = T(c);
	struct radiant_act_fault f = {
		.severity = RADIANT_ACT_TIRE_FAULT_LEAK_SEV,
		.part = RADIANT_ACT_TIRE_FAULT_LEAK_PART,
		.failure = RADIANT_ACT_TIRE_FAULT_LEAK_FAIL,
		.maker_code = 0xFF,
	};
	int64_t rate = round_even(t->leak_rate * 600.0);
	int64_t p = round_even(t->pressure);
	uint8_t data[4];

	rate = rate > 0x7FFF ? 0x7FFF : rate;
	p = p < 0 ? 0 : (p > 0xFFFC ? 0xFFFC : p);
	radiant_act_put_le(data, (uint64_t)(uint16_t)(int16_t)rate, 2);
	radiant_act_put_le(&data[2], (uint64_t)p, 2);
	/* 5.8 rule 6: the leak event (5.14 event 17) and a fault */
	(void)radiant_act_log_event(c, RADIANT_ACT_TIRE_EV_LEAK, data, 4);
	radiant_act_raise_fault(c, &f, false);
}

/* Tire._tick_maintain: the component's own top-up (5.7). */
static void tick_maintain(struct radiant_act_core *c)
{
	struct radiant_act_tire *t = T(c);
	struct radiant_act_proc *p;
	int64_t band;
	int64_t before;
	uint8_t data[3];

	if (c->mode != RADIANT_ACT_TIRE_MAINTAIN || c->teach || !t->has_target ||
	    t->settling || c->locked) {
		return;
	}
	band = param_or(c, P(MAINTAIN_BAND), 50);
	if (!(t->pressure < (double)(t->target - band) && t->cfg.inflate &&
	      fresh(c))) {
		return;
	}
	/* 5.4, 5.8 rules 2 and 3: the setpoint inside the effective limits
	 * and the top-up at most the maximum change; otherwise no top-up (a
	 * loss that large is no slow leak) */
	if (!target_allowed(c, (double)t->target, t->pressure)) {
		return;
	}
	/* The guards of any change (5.8 rules 5 and 8, 5.6), as the model's
	 * motion_gate(): in Maintain the mode and the lock pass, so the fault
	 * bit and the battery remain. A top-up is the tire's own move, so a
	 * low battery refuses it (owner ruling 44: only the rider's command
	 * waits for critical). */
	if (radiant_act_fault_bit(c) || radiant_act_battery_low(c) || t->too_hot ||
	    t->reservoir_empty ||
	    (t->cfg.source == RADIANT_ACT_TIRE_SRC_WHEEL_PUMP &&
	     t->wheel_speed < t->cfg.min_wheel_speed)) {
		return;
	}
	before = (int64_t)t->pressure;
	p = radiant_act_proc_new(c);
	p->slot = RADIANT_ACT_COMPONENT;
	p->number = 0;
	p->opcode = RADIANT_ACT_OP_TIRE_SET_PRESSURE;
	p->cls = RADIANT_ACT_CLS_MOTION;
	p->transport = RADIANT_ACT_TRANSPORT_RADIANT;
	p->arrived = c->now;
	p->reported = true;
	p->internal = true;
	p->rank = RADIANT_ACT_RANK_AUTOMATION;
	p->state = ST(EXECUTING);
	c->motion = radiant_act_proc_index(c, p);
	change_begin(c, p);
	t->ch_has_t_run = true;
	t->ch_t_run = c->now;
	t->top_ups++;
	data[0] = 0;  /* DR_OTHER */
	data[1] = (uint8_t)((before >> 4) & 0xFF);
	data[2] = (uint8_t)(((int64_t)t->target >> 4) & 0xFF);
	(void)radiant_act_log_event(c, RADIANT_ACT_EV_AUTOMATIC_CHANGE, data, 3);
}

/* The change completes, verified (5.14 event 16: from, to). */
static void complete(struct radiant_act_core *c, struct radiant_act_proc *m)
{
	struct radiant_act_tire *t = T(c);
	double from = t->ch_start;
	uint8_t ev[4];

	verify(c);
	radiant_act_set(c, m, ST(COMPLETED), ST(BASIS_MEASURED), -1, -1);
	put_u16(ev, from);
	put_u16(&ev[2], t->pressure);
	(void)radiant_act_log_event(c, RADIANT_ACT_TIRE_EV_COMPLETED, ev, 4);
}

/* 5.8 rule 6 (owner ruling 2026-12-19): a leak the pump cannot outrun. A
 * change keeps inflating for the maker's leak effort, so the pressure falls
 * more slowly and the rider has time to react, then stops and rests where it
 * is, *failed: leak*, with event 18 (puncture suspected) for the head unit's
 * warning. The effort runs from the first tick the loss outran `rate` while
 * inflation was still needed, on a simulated sensor and a real one alike
 * (review d55671e7 02). True when the change ended. */
static bool leak_spent(struct radiant_act_core *c, struct radiant_act_proc *m,
		       double rate)
{
	struct radiant_act_tire *t = T(c);
	int64_t net;
	uint8_t ev[4];

	if (!t->ch_has_leak_t ||
	    (double)(c->now - t->ch_leak_t) <
		    1000.0 * (double)t->cfg.leak_effort_s) {
		return false;
	}
	net = round_even(10.0 * (rate - t->leak_rate));
	net = net > 0x7FFF ? 0x7FFF : (net < -0x7FFF ? -0x7FFF : net);
	put_u16(ev, t->pressure);
	radiant_act_put_le(&ev[2], (uint64_t)(uint16_t)(int16_t)net, 2);
	(void)radiant_act_log_event(c, RADIANT_ACT_TIRE_EV_PUNCTURE, ev, 4);
	fail(c, m, R(LEAK));
	return true;
}

/* The leak effort's clock for a change that still needs inflation (`up`):
 * started while the loss outruns `rate`, stopped when it does not. True
 * when the effort is spent and the change ended. */
static bool leak_effort(struct radiant_act_core *c, struct radiant_act_proc *m,
			bool up, double rate)
{
	struct radiant_act_tire *t = T(c);

	if (up && t->leak_rate >= rate) {
		if (!t->ch_has_leak_t) {
			t->ch_has_leak_t = true;
			t->ch_leak_t = c->now;
		}
		return leak_spent(c, m, rate);
	}
	t->ch_has_leak_t = false;
	return false;
}

/* A change on a real sensor: nothing is dead-reckoned. It completes on a
 * reading within tolerance of the target (or past it), after the settle
 * time on a static-only device (5.8 rule 7); a sensor silent for the step
 * basis age fails it (5.6: valves close, *failed: sensor*, a fault). An
 * exhausted reservoir or cartridge fails it while inflation is still
 * needed (5.6, review 05): the reading stays as measured, and a target
 * already reached settles and completes. A loss the pump cannot outrun
 * while inflation is still needed has the same bounded leak effort as on a
 * simulated sensor (5.8 rule 6, review d55671e7 02). */
static void tick_measured(struct radiant_act_core *c, struct radiant_act_proc *m)
{
	struct radiant_act_tire *t = T(c);
	bool up = (double)t->target > t->ch_start;
	bool reached;

	if ((double)(c->now - t->measured_t) >
	    1000.0 * (double)param_or(c, P(STEP_AGE), 10)) {
		struct radiant_act_fault f = {
			.severity = RADIANT_ACT_TIRE_FAULT_SENSOR_SEV,
			.part = RADIANT_ACT_TIRE_FAULT_SENSOR_PART,
			.failure = RADIANT_ACT_TIRE_FAULT_SENSOR_FAIL,
			.maker_code = 0xFF,
		};

		fail(c, m, R(SENSOR));
		radiant_act_raise_fault(c, &f, true);
		return;
	}
	m->progress = progress(c);
	reached = dabs((double)t->target - t->pressure) <= (double)tolerance(c) ||
		  (up ? t->pressure >= (double)t->target
		      : t->pressure <= (double)t->target);
	if (!reached) {
		if (up && t->reservoir_empty) {
			fail(c, m, R(RESERVOIR_EMPTY));
			return;
		}
		if (leak_effort(c, m, up, inflate_rate(t))) {
			return;
		}
		t->ch_has_settled = false;
		return;
	}
	t->ch_has_leak_t = false;
	if (t->cfg.static_only) {
		if (!t->ch_has_settled) {
			t->ch_has_settled = true;
			t->ch_settled = c->now;
		}
		/* a reading taken after the settle time */
		if (t->measured_t - t->ch_settled < (radiant_act_ms_t)t->cfg.settle_ms) {
			return;
		}
	}
	complete(c, m);
}

static void tick(struct radiant_act_core *c)
{
	struct radiant_act_tire *t = T(c);
	struct radiant_act_proc *m;
	radiant_act_ms_t dt = t->has_last_tick ? c->now - t->last_tick : 0;
	double rate;
	double stepv;
	bool up;

	t->has_last_tick = true;
	t->last_tick = c->now;
	if (t->leak_rate != 0.0 && dt > 0) {
		/* gauge pressure: a tire empties to ambient, never below. Only
		 * a simulated sensor's: a real reading already holds the loss
		 * (review d55671e7 02) */
		if (t->cfg.simulated_sensor) {
			t->pressure -= t->leak_rate * (double)dt / 1000.0;
			if (t->pressure < 0.0) {
				t->pressure = 0.0;
			}
		}
		/* hPa/s against parameter 27's 0.1 hPa/min (5.14) */
		if (t->leak_rate * 600.0 > (double)param_or(c, P(LEAK), 1000) &&
		    !leak_fault_present(c)) {
			raise_leak(c);
		}
	}
	m = radiant_act_motion(c);
	if (m == NULL || radiant_act_proc_terminal(m) || !t->has_target) {
		tick_maintain(c);
		return;
	}
	if (!is_change(c, m)) {
		return;
	}
	/* 5.8 rule 6: a leak effort under way is bounded whatever else holds
	 * the change (a pause to cool, a wheel pump waiting), since those
	 * return before the effort's own test (review d55671e7 07) */
	if (leak_spent(c, m, inflate_rate(t))) {
		return;
	}
	if (m->state == ST(PENDING) &&
	    ((c->teach && !t->ch_has_t_run) || !advance_state(c, m))) {
		return;                 /* 16.6: none starts in teach */
	}
	if (m->state != ST(EXECUTING)) {
		return;
	}
	/* 5.8 rule 2: bounded in time (the leak effort below has its own
	 * bound) */
	if (!t->ch_has_leak_t && t->ch_has_t_run &&
	    (double)(c->now - t->ch_t_run) >= execution_limit_ms(c)) {
		fail(c, m, t->too_hot ? R(TOO_HOT) : R(TIMEOUT));
		return;
	}
	/* 5.4, 5.8 rules 2 and 3: the limits as they are now (a parameter
	 * may have narrowed them), for every change */
	if (!target_allowed(c, (double)t->target, t->ch_start)) {
		fail(c, m, R(OUT_OF_RANGE));
		return;
	}
	if (!advance_state(c, m)) {
		return;
	}
	if (!t->cfg.simulated_sensor) {
		tick_measured(c, m);
		return;
	}
	up = (double)t->target > t->pressure;
	if (up && t->reservoir_empty) {
		fail(c, m, R(RESERVOIR_EMPTY));
		return;
	}
	rate = up ? inflate_rate(t) : deflate_rate(t);
	/* 5.8 rule 6: the leak effort (leak_effort) */
	if (leak_effort(c, m, up, rate)) {
		return;
	}
	stepv = rate * (double)dt / 1000.0;
	if (dabs((double)t->target - t->pressure) <= stepv) {
		t->pressure = (double)t->target;
		t->measured_t = c->now;
		t->last_valid = t->pressure;
		t->has_last_valid = true;
		if (t->cfg.static_only && !t->ch_has_settled) {
			t->ch_has_settled = true;
			t->ch_settled = c->now;
		}
		/* 5.8 rule 7: a static-only device verifies after its settle
		 * time */
		if (t->cfg.static_only &&
		    c->now - t->ch_settled < (radiant_act_ms_t)t->cfg.settle_ms) {
			return;
		}
		complete(c, m);
	} else {
		/* the simulated sensor's reading */
		t->pressure += up ? stepv : -stepv;
		t->measured_t = c->now;
		t->last_valid = t->pressure;
		t->has_last_valid = true;
		m->progress = progress(c);
	}
}

/* ── Inputs ─────────────────────────────────────────────────────────────── */

/* Tire.measure */
void radiant_act_tire_measure(struct radiant_act_core *c, radiant_act_ms_t now,
			      int32_t pressure, bool valid)
{
	struct radiant_act_tire *t = T(c);
	struct radiant_act_proc *m;

	/* never backwards: a caller that read its clock before it took the
	 * app's lock may be a little behind the core's tick */
	if (now > c->now) {
		c->now = now;
	}
	if (pressure >= 0) {
		t->pressure = (double)pressure;
	}
	t->valid = valid;
	m = radiant_act_motion(c);
	if (valid) {
		t->measured_t = now;
		t->last_valid = t->pressure;
		t->has_last_valid = true;
		if (m == NULL || m->state != ST(EXECUTING)) {
			verify(c);
		}
		if (t->settling) {
			int32_t was = t->target;

			rest_at(t, t->pressure);
			if (t->target != was) {
				radiant_act_state_page_changed(c);
			}
		}
	} else if (m != NULL && m->state == ST(EXECUTING)) {
		struct radiant_act_fault f = {
			.severity = RADIANT_ACT_TIRE_FAULT_SENSOR_SEV,
			.part = RADIANT_ACT_TIRE_FAULT_SENSOR_PART,
			.failure = RADIANT_ACT_TIRE_FAULT_SENSOR_FAIL,
			.maker_code = 0xFF,
		};

		/* 5.6: valves close; failed: sensor; a fault */
		fail(c, m, R(SENSOR));
		radiant_act_raise_fault(c, &f, true);
	}
}

void radiant_act_tire_set_wheel_speed(struct radiant_act_core *c,
				      uint16_t speed)
{
	T(c)->wheel_speed = speed;
}

void radiant_act_tire_set_too_hot(struct radiant_act_core *c, bool hot)
{
	T(c)->too_hot = hot;
}

void radiant_act_tire_set_reservoir_empty(struct radiant_act_core *c,
					  bool empty)
{
	T(c)->reservoir_empty = empty;
}

void radiant_act_tire_set_leak(struct radiant_act_core *c, int32_t rate_x10)
{
	T(c)->leak_rate = (double)rate_x10 / 10.0;
}

void radiant_act_tire_set_reservoir(struct radiant_act_core *c, uint8_t level,
				    uint16_t pressure_10hpa,
				    uint8_t cartridges, uint16_t capacity)
{
	struct radiant_act_tire *t = T(c);

	t->level = level;
	t->reservoir_pressure = pressure_10hpa;
	t->cartridges = cartridges;
	t->capacity = capacity;
}

/* ── Pages (5.10) ───────────────────────────────────────────────────────── */

uint16_t radiant_act_tire_pressure(const struct radiant_act_core *c)
{
	return (uint16_t)round_even(T(c)->pressure);
}

/* Tire.tire_activity */
uint8_t radiant_act_tire_activity(const struct radiant_act_core *c)
{
	const struct radiant_act_tire *t = T(c);
	const struct radiant_act_proc *m =
		c->motion == NO_PROC ? NULL : &c->procs[c->motion];

	if (m == NULL || radiant_act_proc_terminal(m)) {
		return RADIANT_ACT_TIRE_IDLE;
	}
	if (m->state != ST(EXECUTING)) {
		return RADIANT_ACT_TIRE_PENDING;
	}
	if (t->has_target && t->pressure == (double)t->target) {
		return RADIANT_ACT_TIRE_MEASURING; /* at the target, settling */
	}
	return t->has_target && (double)t->target > t->pressure
		       ? RADIANT_ACT_TIRE_INFLATING
		       : RADIANT_ACT_TIRE_DEFLATING;
}

/* Tire.validity: FC 5.3's table. Faulted with the sensor fault raised,
 * unavailable with no valid reading, provisional while a change flows or
 * settles, else valid. How old the reading is goes on page 2. */
uint8_t radiant_act_tire_validity(const struct radiant_act_core *c)
{
	uint8_t activity;

	if (!T(c)->valid) {
		for (uint8_t i = 0; i < c->nfaults; i++) {
			if (c->faults[i].severity ==
				    RADIANT_ACT_TIRE_FAULT_SENSOR_SEV &&
			    c->faults[i].part == RADIANT_ACT_TIRE_FAULT_SENSOR_PART &&
			    c->faults[i].failure ==
				    RADIANT_ACT_TIRE_FAULT_SENSOR_FAIL) {
				return RADIANT_ACT_TIRE_V_FAULTED;
			}
		}
		return RADIANT_ACT_TIRE_V_UNAVAILABLE;
	}
	activity = radiant_act_tire_activity(c);
	if (activity >= RADIANT_ACT_TIRE_INFLATING &&
	    activity <= RADIANT_ACT_TIRE_MEASURING) {
		return RADIANT_ACT_TIRE_V_PROVISIONAL;
	}
	return RADIANT_ACT_TIRE_V_VALID;
}

void radiant_act_tire_p1_encode(const struct radiant_act_tire_p1 *p,
				uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_STATE;
	out[1] = (uint8_t)((p->seq & 0x0Fu) | (uint8_t)(p->activity << 4));
	radiant_act_put_le(&out[2], p->pressure, 2);
	radiant_act_put_le(&out[4], p->target, 2);
	out[6] = (uint8_t)((p->validity & 3u) | (p->target_set ? 4u : 0u) |
			   (p->fault ? 8u : 0u) | (p->locked ? 0x10u : 0u) |
			   (uint8_t)((p->mode & 7u) << 5));
	out[7] = 0xFF;
}

int radiant_act_tire_p1_decode(const uint8_t in[8],
			       struct radiant_act_tire_p1 *p)
{
	if (in[0] != RADIANT_ACT_PAGE_STATE) {
		return -EINVAL;
	}
	p->seq = in[1] & 0x0Fu;
	p->activity = in[1] >> 4;
	p->pressure = (uint16_t)radiant_act_get_le(&in[2], 2);
	p->target = (uint16_t)radiant_act_get_le(&in[4], 2);
	p->validity = in[6] & 3u;
	p->target_set = (in[6] & 4u) != 0u;
	p->fault = (in[6] & 8u) != 0u;
	p->locked = (in[6] & 0x10u) != 0u;
	p->mode = in[6] >> 5;
	return 0;
}

void radiant_act_tire_p2_encode(const struct radiant_act_tire_p2 *p,
				uint8_t out[8])
{
	out[0] = 2;
	out[1] = (uint8_t)((p->seq & 0x0Fu) | (uint8_t)(p->source << 4));
	radiant_act_put_le(&out[2], p->verified, 2);
	out[4] = p->verified_age;
	out[5] = (uint8_t)((p->last_state & 0x0Fu) | (uint8_t)(p->last_slot << 4));
	out[6] = p->limits_set ? 1u : 0u;
	out[7] = p->measurement_age;
}

int radiant_act_tire_p2_decode(const uint8_t in[8],
			       struct radiant_act_tire_p2 *p)
{
	if (in[0] != 2u) {
		return -EINVAL;
	}
	p->seq = in[1] & 0x0Fu;
	p->source = in[1] >> 4;
	p->verified = (uint16_t)radiant_act_get_le(&in[2], 2);
	p->verified_age = in[4];
	p->last_state = in[5] & 0x0Fu;
	p->last_slot = in[5] >> 4;
	p->limits_set = (in[6] & 1u) != 0u;
	p->measurement_age = in[7];
	return 0;
}

void radiant_act_tire_p3_encode(const struct radiant_act_tire_p3 *p,
				uint8_t out[8])
{
	out[0] = 3;
	out[1] = p->seq & 0x0Fu;
	radiant_act_put_le(&out[2], p->floor, 2);
	radiant_act_put_le(&out[4], p->ceiling, 2);
	radiant_act_put_le(&out[6], p->tolerance, 2);
}

int radiant_act_tire_p3_decode(const uint8_t in[8],
			       struct radiant_act_tire_p3 *p)
{
	if (in[0] != 3u) {
		return -EINVAL;
	}
	p->seq = in[1] & 0x0Fu;
	p->floor = (uint16_t)radiant_act_get_le(&in[2], 2);
	p->ceiling = (uint16_t)radiant_act_get_le(&in[4], 2);
	p->tolerance = (uint16_t)radiant_act_get_le(&in[6], 2);
	return 0;
}

void radiant_act_tire_p4_encode(const struct radiant_act_tire_p4 *p,
				uint8_t out[8])
{
	out[0] = 4;
	out[1] = p->seq & 0x0Fu;
	out[2] = p->level;
	radiant_act_put_le(&out[3], p->reservoir_pressure, 2);
	out[5] = p->cartridges;
	radiant_act_put_le(&out[6], p->capacity, 2);
}

int radiant_act_tire_p4_decode(const uint8_t in[8],
			       struct radiant_act_tire_p4 *p)
{
	if (in[0] != 4u) {
		return -EINVAL;
	}
	p->seq = in[1] & 0x0Fu;
	p->level = in[2];
	p->reservoir_pressure = (uint16_t)radiant_act_get_le(&in[3], 2);
	p->cartridges = in[5];
	p->capacity = (uint16_t)radiant_act_get_le(&in[6], 2);
	return 0;
}

static void p1_now(struct radiant_act_core *c, struct radiant_act_tire_p1 *s)
{
	const struct radiant_act_tire *t = T(c);

	s->seq = c->seq;
	s->activity = radiant_act_tire_activity(c);
	s->pressure = radiant_act_tire_pressure(c);
	s->target = t->has_target ? (uint16_t)t->target : 0xFFFFu;
	s->validity = radiant_act_tire_validity(c);
	s->target_set = t->target_set;
	s->fault = radiant_act_fault_bit(c);
	s->locked = c->locked;
	s->mode = c->mode < 7u ? c->mode : 7u;
}

static void p2_now(struct radiant_act_core *c, struct radiant_act_tire_p2 *s)
{
	const struct radiant_act_tire *t = T(c);
	int64_t vage = (c->now - t->verified_t) / 1000;
	int64_t age = (c->now - t->measured_t) / 250;
	int64_t lo;
	int64_t hi;

	s->seq = c->seq;
	/* NEW-AMBIGUITY: the source of the current target (5.10 page 2 byte 1
	 * bits 4-7) - the model sends 0, none, always. */
	s->source = 0;
	s->verified = (uint16_t)round_even(t->verified);
	s->verified_age = (uint8_t)(vage > 0xFC ? 0xFC : vage);
	radiant_act_last(c, &s->last_state, &s->last_slot);
	s->limits_set = radiant_act_tire_limits(c, &lo, &hi);
	s->measurement_age = (uint8_t)(age > 0xFC ? 0xFC : age);
}

static void p3_now(struct radiant_act_core *c, struct radiant_act_tire_p3 *s)
{
	int64_t lo;
	int64_t hi;

	s->seq = c->seq;
	if (radiant_act_tire_limits(c, &lo, &hi)) {
		s->floor = (uint16_t)lo;
		s->ceiling = (uint16_t)hi;
	} else {
		s->floor = 0xFFFE;    /* not available */
		s->ceiling = 0xFFFE;
	}
	s->tolerance = (uint16_t)tolerance(c);
}

static void page1(struct radiant_act_core *c, uint8_t out[8])
{
	struct radiant_act_tire_p1 s;

	p1_now(c, &s);
	radiant_act_tire_p1_encode(&s, out);
}

static bool kind_page(struct radiant_act_core *c, uint8_t page, uint8_t out[8])
{
	const struct radiant_act_tire *t = T(c);

	switch (page) {
	case 1:
		page1(c, out);
		return true;
	case 2: {
		struct radiant_act_tire_p2 s;

		p2_now(c, &s);
		radiant_act_tire_p2_encode(&s, out);
		return true;
	}
	case 3: {
		struct radiant_act_tire_p3 s;

		p3_now(c, &s);
		radiant_act_tire_p3_encode(&s, out);
		return true;
	}
	case 4: {
		struct radiant_act_tire_p4 s = {
			.seq = c->seq,
			.level = t->level,
			.reservoir_pressure = t->reservoir_pressure,
			.cartridges = t->cartridges,
			.capacity = t->capacity,
		};

		if (!has_reservoir_page(&t->cfg)) {
			return false;
		}
		radiant_act_tire_p4_encode(&s, out);
		return true;
	}
	default:
		return false;
	}
}

/* Tire.kind_rotation: page 2 and page 3 once in 16, page 4 once in 16 on a
 * reservoir; page 1 the rest. */
static uint8_t rotation(struct radiant_act_core *c, uint32_t n)
{
	if (has_reservoir_page(&T(c)->cfg) && n % 16u == 8u) {
		return 4;
	}
	switch (n % 16u) {
	case 4:
		return 2;
	case 12:
		return 3;
	default:
		return 1;
	}
}

/* ── Declarations 16-19 (5.5) ───────────────────────────────────────────── */

static bool declaration(struct radiant_act_core *c, uint8_t i, uint8_t out[8])
{
	const struct radiant_act_tire_config *tc = &T(c)->cfg;
	uint8_t v[6];

	switch (i) {
	case 0:
		v[0] = tc->inflate ? tc->source : 0xFDu;
		v[1] = tc->deflate ? 1u : 0xFDu;   /* vent to ambient */
		v[2] = (uint8_t)(1u | (tc->static_only ? 2u : 0u));
		v[3] = tc->min_wheel_speed;
		radiant_act_put_le(&v[4], tc->settle_ms, 2);
		radiant_act_p57_encode(16, v, 6, out);
		return true;
	case 1: {
		uint16_t up = tc->inflate_rate > 0xFFFCu ? 0xFFFCu : tc->inflate_rate;
		uint16_t down = tc->deflate_rate > 0xFFFCu ? 0xFFFCu
							   : tc->deflate_rate;

		radiant_act_put_le(v, tc->inflate ? up : 0xFFFDu, 2);
		radiant_act_put_le(&v[2], tc->deflate ? down : 0xFFFDu, 2);
		radiant_act_put_le(&v[4],
				   tc->source == RADIANT_ACT_TIRE_SRC_WHEEL_PUMP &&
						   tc->inflate
					   ? tc->inflate_per_km
					   : 0xFFFDu,
				   2);
		radiant_act_p57_encode(17, v, 6, out);
		return true;
	}
	case 2:
		radiant_act_put_le(v, tc->accuracy_fixed, 2);
		v[2] = tc->accuracy_pct;
		v[3] = tc->quality_resolution;
		radiant_act_put_le(&v[4], tc->min_tolerance, 2);
		radiant_act_p57_encode(18, v, 6, out);
		return true;
	case 3:
		radiant_act_put_le(v, tc->hw_floor, 2);
		radiant_act_put_le(&v[2], tc->hw_ceiling, 2);
		radiant_act_p57_encode(19, v, 4, out);
		return true;
	default:
		return false;
	}
}

/* ── Tire Data (BLE, 5.14) ──────────────────────────────────────────────── */

int radiant_act_tire_data_encode(const struct radiant_act_tire_data *d,
				 uint8_t *out, size_t cap)
{
	if (cap < RADIANT_ACT_TIRE_DATA_LEN) {
		return -EINVAL;
	}
	radiant_act_put_le(out, d->flags, 2);
	out[2] = d->activity;
	radiant_act_put_le(&out[3], d->pressure, 2);
	radiant_act_put_le(&out[5], d->target, 2);
	out[7] = d->status;
	out[8] = d->source;
	radiant_act_put_le(&out[9], d->verified, 2);
	out[11] = d->verified_age;
	out[12] = d->last_procedure;
	out[13] = d->limits;
	out[14] = d->measurement_age;
	radiant_act_put_le(&out[15], d->floor, 2);
	radiant_act_put_le(&out[17], d->ceiling, 2);
	radiant_act_put_le(&out[19], d->tolerance, 2);
	return RADIANT_ACT_TIRE_DATA_LEN;
}

int radiant_act_tire_data_decode(const uint8_t *in, size_t len,
				 struct radiant_act_tire_data *d)
{
	if (len < RADIANT_ACT_TIRE_DATA_LEN) {
		return -EINVAL;
	}
	d->flags = (uint16_t)radiant_act_get_le(in, 2);
	d->activity = in[2];
	d->pressure = (uint16_t)radiant_act_get_le(&in[3], 2);
	d->target = (uint16_t)radiant_act_get_le(&in[5], 2);
	d->status = in[7];
	d->source = in[8];
	d->verified = (uint16_t)radiant_act_get_le(&in[9], 2);
	d->verified_age = in[11];
	d->last_procedure = in[12];
	d->limits = in[13];
	d->measurement_age = in[14];
	d->floor = (uint16_t)radiant_act_get_le(&in[15], 2);
	d->ceiling = (uint16_t)radiant_act_get_le(&in[17], 2);
	d->tolerance = (uint16_t)radiant_act_get_le(&in[19], 2);
	return RADIANT_ACT_TIRE_DATA_LEN;
}

/* Tire.data_value */
int radiant_act_tire_data(struct radiant_act_core *c, uint8_t *out, size_t cap)
{
	uint8_t p1[8];
	uint8_t p2[8];
	uint8_t p3[8];
	struct radiant_act_tire_data d;

	page1(c, p1);
	(void)kind_page(c, 2, p2);
	(void)kind_page(c, 3, p3);
	d.flags = 0;
	d.activity = p1[1] >> 4;
	d.pressure = (uint16_t)radiant_act_get_le(&p1[2], 2);
	d.target = (uint16_t)radiant_act_get_le(&p1[4], 2);
	d.status = p1[6];
	d.source = p2[1] >> 4;
	d.verified = (uint16_t)radiant_act_get_le(&p2[2], 2);
	d.verified_age = p2[4];
	d.last_procedure = p2[5];
	d.limits = p2[6];
	d.measurement_age = p2[7];
	d.floor = (uint16_t)radiant_act_get_le(&p3[2], 2);
	d.ceiling = (uint16_t)radiant_act_get_le(&p3[4], 2);
	d.tolerance = (uint16_t)radiant_act_get_le(&p3[6], 2);
	return radiant_act_tire_data_encode(&d, out, cap);
}

int radiant_act_tire_ble_data(void *user, uint8_t which, uint8_t *out,
			      size_t cap)
{
	if (which != 0u) {
		return 0;
	}
	return radiant_act_tire_data((struct radiant_act_core *)user, out, cap);
}

/* ── The ops ────────────────────────────────────────────────────────────── */

/* SET_PRESSURE (5.14): 0-1 target, uint16, hPa; 2 [reason]. */
static const struct radiant_act_layout L_SET_PRESSURE = {
	2, { { 2u, 0u }, { 1u, RADIANT_ACT_PF_OPTIONAL | RADIANT_ACT_PF_REASON } }
};

const struct radiant_act_kind_ops radiant_act_tire_ops = {
	.kind_op_class = { [0] = RADIANT_ACT_CLS_MOTION },
	.kind_layouts = { [0] = &L_SET_PRESSURE },
	.params = tire_params,
	.nparams = NPARAMS,
	.validate = validate,
	.validate_parameter = validate_parameter,
	.handle = handle,
	.action = action,
	.override_exempt = override_exempt,
	.auto_keeps_setpoint = true, /* Maintain (5.7) */
	.on_low_battery = on_low_battery,
	.stop_motion = stop_motion,
	.motion_survives = motion_survives,
	.on_parameter = on_parameter,
	.on_set = on_set,
	.tick = tick,
	.list_param = list_param,
	.set_list_param = set_list_param,
	.page1 = page1,
	.kind_page = kind_page,
	.rotation = rotation,
	.declaration = declaration,
};
