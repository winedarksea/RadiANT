/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_shifting.c - the gear changer kind (docs/radiant-shifting.md)
 * on radiant_act_core. See radiant_act_shifting.h.
 *
 * Provenance: this project's own specification; the reference model is
 * tools/ant_component.py class GearChanger, followed rule for rule (the
 * parity run tools/ec_kind_parity.py shifting replays it against this
 * file). No ANT+ document and no maker's firmware was read for it.
 *
 * Kernel-free: no kernel call, no allocation, no clock read.
 */
#include <errno.h>
#include <string.h>

#include <radiant/radiant_act_shifting.h>

#define ST(x)  RADIANT_ACT_##x
#define R(x)   RADIANT_ACT_R_##x
#define OP(x)  RADIANT_ACT_OP_##x
#define CLS(x) RADIANT_ACT_CLS_##x
#define SH(x)  RADIANT_ACT_SHIFTING_##x

#define NO_PROC RADIANT_ACT_NO_PROC

static struct radiant_act_shifting *st(struct radiant_act_core *c)
{
	return c->kind_state;
}

static uint8_t lo(uint32_t v)
{
	return (uint8_t)(v & 0xFFu);
}

static uint8_t hi(uint32_t v)
{
	return (uint8_t)((v >> 8) & 0xFFu);
}

static uint16_t le16(const uint8_t *b)
{
	return (uint16_t)(b[0] | (uint16_t)(b[1] << 8));
}

/* ── Codecs ─────────────────────────────────────────────────────────────── */

void radiant_act_shifting_p1_encode(const struct radiant_act_shifting_p1 *p,
				    uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_STATE;
	out[1] = (uint8_t)((p->seq & 0x0Fu) | (uint8_t)((p->mode & 0x0Fu) << 4));
	out[2] = p->gear;
	out[3] = p->requested_gear;
	out[4] = p->gear_count;
	out[5] = (uint8_t)((p->basis & 3u) | (p->moving ? 0x04u : 0u) |
			   (p->fault ? 0x08u : 0u) |
			   (p->rider_override ? 0x10u : 0u) |
			   (p->request_present ? 0x20u : 0u) |
			   (p->hold_active ? 0x40u : 0u));
	out[6] = (uint8_t)((p->shift_count & 0x0Fu) |
			   (uint8_t)((p->last_procedure & 0x0Fu) << 4));
	out[7] = 0xFF;
}

int radiant_act_shifting_p1_decode(const uint8_t in[8],
				   struct radiant_act_shifting_p1 *p)
{
	if (in[0] != RADIANT_ACT_PAGE_STATE) {
		return -EINVAL;
	}
	p->seq = in[1] & 0x0Fu;
	p->mode = in[1] >> 4;
	p->gear = in[2];
	p->requested_gear = in[3];
	p->gear_count = in[4];
	p->basis = in[5] & 3u;
	p->moving = (in[5] & 0x04u) != 0u;
	p->fault = (in[5] & 0x08u) != 0u;
	p->rider_override = (in[5] & 0x10u) != 0u;
	p->request_present = (in[5] & 0x20u) != 0u;
	p->hold_active = (in[5] & 0x40u) != 0u;
	p->shift_count = in[6] & 0x0Fu;
	p->last_procedure = in[6] >> 4;
	return 0;
}

void radiant_act_shifting_p2_encode(const struct radiant_act_shifting_p2 *p,
				    uint8_t out[8])
{
	out[0] = 2u;
	out[1] = (uint8_t)((p->seq & 0x0Fu) | (p->automatic_seen ? 0x10u : 0u));
	out[2] = (uint8_t)p->trim;
	out[3] = p->refused_easier;
	out[4] = p->refused_harder;
	out[5] = p->failed;
	out[6] = p->decision_reason;
	out[7] = p->source & 0x0Fu;
}

int radiant_act_shifting_p2_decode(const uint8_t in[8],
				   struct radiant_act_shifting_p2 *p)
{
	if (in[0] != 2u) {
		return -EINVAL;
	}
	p->seq = in[1] & 0x0Fu;
	p->automatic_seen = (in[1] & 0x10u) != 0u;
	p->trim = (int8_t)in[2];
	p->refused_easier = in[3];
	p->refused_harder = in[4];
	p->failed = in[5];
	p->decision_reason = in[6];
	p->source = in[7] & 0x0Fu;
	return 0;
}

/* The six bytes of a record (page 3 bytes 1-6; a Data records entry). */
static void record_put(const struct radiant_act_shifting_record *r,
		       uint8_t out[6])
{
	out[0] = r->quantity;
	out[1] = lo(r->value);
	out[2] = hi(r->value);
	out[3] = (uint8_t)((r->validity & 3u) | ((r->source & 3u) << 2) |
			   ((r->calibration & 3u) << 4) |
			   (r->used_now ? 0x40u : 0u) |
			   (r->triggered_last ? 0x80u : 0u));
	out[4] = lo(r->age);
	out[5] = hi(r->age);
}

static void record_get(const uint8_t in[6],
		       struct radiant_act_shifting_record *r)
{
	r->quantity = in[0];
	r->value = le16(&in[1]);
	r->validity = in[3] & 3u;
	r->source = (in[3] >> 2) & 3u;
	r->calibration = (in[3] >> 4) & 3u;
	r->used_now = (in[3] & 0x40u) != 0u;
	r->triggered_last = (in[3] & 0x80u) != 0u;
	r->age = le16(&in[4]);
}

void radiant_act_shifting_p3_encode(const struct radiant_act_shifting_record *r,
				    uint8_t out[8])
{
	out[0] = 3u;
	record_put(r, &out[1]);
	out[7] = r->seq & 0x0Fu;
}

int radiant_act_shifting_p3_decode(const uint8_t in[8],
				   struct radiant_act_shifting_record *r)
{
	if (in[0] != 3u) {
		return -EINVAL;
	}
	record_get(&in[1], r);
	r->seq = in[7] & 0x0Fu;
	return 0;
}

void radiant_act_shifting_decl16_encode(const struct radiant_act_shifting_decl16 *d,
					uint8_t out[8])
{
	const uint8_t v[6] = { d->type, (uint8_t)(d->capabilities & 0x3Fu),
			       d->max_gears, d->max_per_command,
			       lo(d->shift_time_ms), hi(d->shift_time_ms) };

	radiant_act_p57_encode(16u, v, sizeof(v), out);
}

int radiant_act_shifting_decl16_decode(const uint8_t in[8],
				       struct radiant_act_shifting_decl16 *d)
{
	if (in[0] != RADIANT_ACT_PAGE_DECLARATION || in[1] != 16u) {
		return -EINVAL;
	}
	d->type = in[2];
	d->capabilities = in[3] & 0x3Fu;
	d->max_gears = in[4];
	d->max_per_command = in[5];
	d->shift_time_ms = le16(&in[6]);
	return 0;
}

void radiant_act_shifting_decl17_encode(const struct radiant_act_shifting_decl17 *d,
					uint8_t out[8])
{
	const uint8_t v[5] = { d->wake_sources, d->awake_10s, d->keepalive_10ms,
			       d->max_waiting, d->standby_5ms };

	radiant_act_p57_encode(17u, v, sizeof(v), out);
}

int radiant_act_shifting_decl17_decode(const uint8_t in[8],
				       struct radiant_act_shifting_decl17 *d)
{
	if (in[0] != RADIANT_ACT_PAGE_DECLARATION || in[1] != 17u) {
		return -EINVAL;
	}
	d->wake_sources = in[2];
	d->awake_10s = in[3];
	d->keepalive_10ms = in[4];
	d->max_waiting = in[5];
	d->standby_5ms = in[6];
	return 0;
}

void radiant_act_shifting_decl18_encode(uint8_t gear, uint8_t entries,
					uint8_t value_kind, uint16_t value,
					uint8_t out[8])
{
	const uint8_t v[5] = { gear, entries, value_kind, lo(value), hi(value) };

	radiant_act_p57_encode(18u, v, sizeof(v), out);
}

int radiant_act_shifting_decl18_decode(const uint8_t in[8], uint8_t *gear,
				       uint8_t *entries, uint8_t *value_kind,
				       uint16_t *value)
{
	if (in[0] != RADIANT_ACT_PAGE_DECLARATION || in[1] != 18u) {
		return -EINVAL;
	}
	*gear = in[2];
	*entries = in[3];
	*value_kind = in[4];
	*value = le16(&in[5]);
	return 0;
}

void radiant_act_shifting_decl19_encode(uint8_t steps, uint16_t step_size,
					uint8_t out[8])
{
	const uint8_t v[3] = { steps, lo(step_size), hi(step_size) };

	radiant_act_p57_encode(19u, v, sizeof(v), out);
}

int radiant_act_shifting_decl19_decode(const uint8_t in[8], uint8_t *steps,
				       uint16_t *step_size)
{
	if (in[0] != RADIANT_ACT_PAGE_DECLARATION || in[1] != 19u) {
		return -EINVAL;
	}
	*steps = in[2];
	*step_size = le16(&in[3]);
	return 0;
}

int radiant_act_shifting_data_encode(const struct radiant_act_shifting_data *d,
				     uint8_t *out, size_t cap)
{
	size_t n = SH(DATA_FIXED);
	uint16_t f = d->flags;

	if ((f & ~(uint16_t)(1u | SH(DATA_F_COUNTERS) | SH(DATA_F_RECORDS))) != 0u ||
	    d->nrecords > SH(DATA_RECORDS)) {
		return -EINVAL;
	}
	if ((f & SH(DATA_F_COUNTERS)) != 0u) {
		n += SH(DATA_COUNTERS);
	}
	if ((f & SH(DATA_F_RECORDS)) != 0u) {
		n += 1u + 6u * d->nrecords;
	}
	if (cap < n) {
		return -EINVAL;
	}
	out[0] = lo(f);
	out[1] = hi(f);
	out[2] = d->mode & 0x0Fu;
	out[3] = d->gear;
	out[4] = d->requested_gear;
	out[5] = d->gear_count;
	out[6] = d->state & 0x7Fu;
	out[7] = (uint8_t)((d->shift_count & 0x0Fu) |
			   (uint8_t)((d->last_procedure & 0x0Fu) << 4));
	n = SH(DATA_FIXED);
	if ((f & SH(DATA_F_COUNTERS)) != 0u) {
		const struct radiant_act_shifting_p2 *k = &d->counters;

		out[n++] = k->automatic_seen ? 1u : 0u;
		out[n++] = (uint8_t)k->trim;
		out[n++] = k->refused_easier;
		out[n++] = k->refused_harder;
		out[n++] = k->failed;
		out[n++] = k->decision_reason;
		out[n++] = k->source & 0x0Fu;
	}
	if ((f & SH(DATA_F_RECORDS)) != 0u) {
		out[n++] = d->nrecords;
		for (uint8_t i = 0; i < d->nrecords; i++) {
			record_put(&d->records[i], &out[n]);
			n += 6u;
		}
	}
	return (int)n;
}

int radiant_act_shifting_data_decode(const uint8_t *in, size_t len,
				     struct radiant_act_shifting_data *d)
{
	size_t n = SH(DATA_FIXED);

	memset(d, 0, sizeof(*d));
	d->unknown_flag = -1;
	if (len < SH(DATA_FIXED)) {
		return -EINVAL;
	}
	d->flags = le16(in);
	d->mode = in[2] & 0x0Fu;
	d->gear = in[3];
	d->requested_gear = in[4];
	d->gear_count = in[5];
	d->state = in[6] & 0x7Fu;
	d->shift_count = in[7] & 0x0Fu;
	d->last_procedure = in[7] >> 4;
	if ((d->flags & SH(DATA_F_COUNTERS)) != 0u) {
		if (len < n + SH(DATA_COUNTERS)) {
			return -EINVAL;
		}
		d->counters.automatic_seen = (in[n] & 1u) != 0u;
		d->counters.trim = (int8_t)in[n + 1u];
		d->counters.refused_easier = in[n + 2u];
		d->counters.refused_harder = in[n + 3u];
		d->counters.failed = in[n + 4u];
		d->counters.decision_reason = in[n + 5u];
		d->counters.source = in[n + 6u] & 0x0Fu;
		n += SH(DATA_COUNTERS);
	}
	if ((d->flags & SH(DATA_F_RECORDS)) != 0u) {
		uint8_t count;

		if (len < n + 1u) {
			return -EINVAL;
		}
		count = in[n++];
		if (len < n + 6u * (size_t)count) {
			return -EINVAL;
		}
		for (uint8_t i = 0; i < count; i++) {
			if (i < SH(DATA_RECORDS)) {
				record_get(&in[n], &d->records[i]);
				d->nrecords++;
			}
			n += 6u;
		}
	}
	/* A flag this decoder does not know (bits 3-15): what it has stands
	 * (12.2). */
	for (int bit = 3; bit < 16; bit++) {
		if ((d->flags >> bit) & 1u) {
			d->unknown_flag = bit;
			break;
		}
	}
	return 0;
}

/* ── Control Point bodies (5.4) ─────────────────────────────────────────── */

static size_t with_reason(uint8_t *out, size_t n, uint8_t reason)
{
	if (reason == 0xFFu) {
		return n;
	}
	out[n] = reason;
	return n + 1u;
}

size_t radiant_act_shifting_shift_body(uint8_t seq, int8_t n, uint8_t reason,
				       uint8_t out[4])
{
	out[0] = SH(OP_SHIFT);
	out[1] = seq;
	out[2] = (uint8_t)n;
	return with_reason(out, 3, reason);
}

size_t radiant_act_shifting_set_gear_body(uint8_t gear, uint8_t reason,
					  uint8_t out[3])
{
	out[0] = SH(OP_SET_GEAR);
	out[1] = gear;
	return with_reason(out, 2, reason);
}

size_t radiant_act_shifting_toggle_body(uint8_t seq, uint8_t reason,
					uint8_t out[3])
{
	out[0] = SH(OP_TOGGLE);
	out[1] = seq;
	return with_reason(out, 2, reason);
}

size_t radiant_act_shifting_trim_body(uint8_t seq, int8_t n, uint8_t reason,
				      uint8_t out[4])
{
	out[0] = SH(OP_TRIM);
	out[1] = seq;
	out[2] = (uint8_t)n;
	return with_reason(out, 3, reason);
}

size_t radiant_act_shifting_input_body(uint8_t seq, uint8_t control,
				       uint8_t function, uint8_t action,
				       uint8_t press_id, uint8_t press_age_10ms,
				       uint8_t out[7])
{
	out[0] = OP(INPUT);
	out[1] = seq;
	out[2] = control;
	out[3] = function;
	out[4] = action;
	out[5] = press_id;
	out[6] = press_age_10ms;
	return 7;
}

#define RS (RADIANT_ACT_PF_OPTIONAL | RADIANT_ACT_PF_REASON)

static const struct radiant_act_layout shift_layout = {
	3, { { 1u, 0u }, { 1u, RADIANT_ACT_PF_SIGNED }, { 1u, RS } }
};
static const struct radiant_act_layout one_layout = {
	2, { { 1u, 0u }, { 1u, RS } }
};
static const struct radiant_act_layout recover_layout = {
	1, { { 1u, RS } }
};

const struct radiant_act_layout *const radiant_act_shifting_layouts[5] = {
	&shift_layout, &one_layout, &one_layout, &recover_layout, &shift_layout,
};

/* ── Parameters (5.5) ───────────────────────────────────────────────────── */

#define PD_B (RADIANT_ACT_PD_WRITABLE | RADIANT_ACT_PD_PERSISTS | \
	      RADIANT_ACT_PD_STATIONARY | RADIANT_ACT_PD_HAS_MIN | \
	      RADIANT_ACT_PD_HAS_MAX)
#define PD_D (PD_B | RADIANT_ACT_PD_HAS_DEF)
#define U10  RADIANT_ACT_U_10MS

static const struct radiant_act_param_def gc_params[] = {
	{ SH(P_GEAR_COUNT), RADIANT_ACT_T_U8, RADIANT_ACT_U_NONE, PD_B,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 1, 1, 252, 0, 0, "gear count", NULL },
	{ SH(P_GEAR_TABLE), RADIANT_ACT_T_BYTES, RADIANT_ACT_U_NONE,
	  RADIANT_ACT_PD_WRITABLE | RADIANT_ACT_PD_LIST |
		  RADIANT_ACT_PD_STATIONARY | RADIANT_ACT_PD_PERSISTS,
	  RADIANT_ACT_SETCLS_CONFIG, 252, 5, 0, 0, 0, 0, "gear table", NULL },
	{ SH(P_TRIM), RADIANT_ACT_T_S8, RADIANT_ACT_U_NONE,
	  PD_D & ~RADIANT_ACT_PD_STATIONARY, RADIANT_ACT_SETCLS_MODE, 0, 1, -127,
	  127, 0, 0, "trim offset", NULL },
	{ SH(P_HOLD_DELAY), RADIANT_ACT_T_U8, U10, PD_D,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 1, 20, 200, 0, 50, "hold delay", NULL },
	/* from the keep-alive interval (declaration 17 byte 4, 100 ms) */
	{ SH(P_REPEAT), RADIANT_ACT_T_U8, U10, PD_D, RADIANT_ACT_SETCLS_CONFIG,
	  0, 1, 10, 100, 0, 20, "repeat interval", NULL },
	{ SH(P_MAX_PER_HOLD), RADIANT_ACT_T_U8, RADIANT_ACT_U_NONE, PD_D,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 1, 1, 252, 0, 3, "max shifts per hold",
	  NULL },
	{ SH(P_CHORD_WINDOW), RADIANT_ACT_T_U8, U10, PD_D,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 1, 2, 20, 0, 6, "chord window", NULL },
	{ SH(P_AUTO_CHORD), RADIANT_ACT_T_U8, RADIANT_ACT_U_NONE, PD_D,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 1, 0, 1, 0, 1, "auto chord", NULL },
	{ SH(P_LONG_PRESS), RADIANT_ACT_T_U8, U10, PD_D,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 1, 20, 200, 0, 50, "long press time",
	  NULL },
	{ SH(P_DOUBLE), RADIANT_ACT_T_U8, U10, PD_D, RADIANT_ACT_SETCLS_CONFIG,
	  0, 1, 10, 100, 0, 30, "double press window", NULL },
	{ SH(P_LOW_BATTERY), RADIANT_ACT_T_U8, RADIANT_ACT_U_PCT, PD_D,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 1, 1, 50, 0, 10, "low battery", NULL },
};

#define NPARAMS (sizeof(gc_params) / sizeof(gc_params[0]))

static int64_t param(const struct radiant_act_core *c, uint8_t pid, int64_t dflt)
{
	int64_t v;

	return radiant_act_param(c, pid, &v) ? v : dflt;
}

/* The core keeps kind parameter i at params[10 + i]. */
static void put_param(struct radiant_act_core *c, uint8_t pid, int64_t v)
{
	for (uint8_t i = 0; i < NPARAMS; i++) {
		if (gc_params[i].pid == pid) {
			c->params[10u + i] = v;
			c->params_set |= 1u << (10u + i);
			return;
		}
	}
}

int radiant_act_shifting_count(const struct radiant_act_core *c)
{
	int64_t v;

	return radiant_act_param(c, SH(P_GEAR_COUNT), &v) ? (int)v : -1;
}

static int count_of(struct radiant_act_core *c)
{
	return radiant_act_shifting_count(c);
}

/* ── Gear Changer Data notifications (section 10) ───────────────────────── */

static void maybe_notify(struct radiant_act_core *c)
{
	struct radiant_act_shifting *s = st(c);
	uint8_t v[SH(DATA_MAX)];
	int n;

	if (!c->cfg.has_ble) {
		return;
	}
	n = radiant_act_shifting_data(c, v, sizeof(v));
	if (n < 7) {
		return;
	}
	if (s->has_notified && memcmp(s->notified, &v[2], 5) == 0) {
		return;
	}
	s->has_notified = true;
	memcpy(s->notified, &v[2], 5);
	if (s->notify != NULL) {
		s->notify(s->notify_user, v, (size_t)n);
	}
}

/* ── The waiting steps (3.9) ────────────────────────────────────────────── */

/* The procedure of waiting entry i, or NULL when a full pool reclaimed it. */
static struct radiant_act_proc *wq_at(struct radiant_act_core *c, uint8_t i)
{
	struct radiant_act_shifting *s = st(c);
	struct radiant_act_proc *p = radiant_act_proc_at(c, s->wq[i]);

	return p != NULL && p->used && p->serial == s->wq_serial[i] ? p : NULL;
}

/* The oldest waiting step, taken off the queue (skipping reclaimed ones). */
static struct radiant_act_proc *wq_popleft(struct radiant_act_core *c)
{
	struct radiant_act_shifting *s = st(c);

	while (s->wq_n != 0u) {
		struct radiant_act_proc *p = wq_at(c, 0);

		memmove(&s->wq[0], &s->wq[1], s->wq_n - 1u);
		memmove(&s->wq_serial[0], &s->wq_serial[1],
			sizeof(s->wq_serial[0]) * (s->wq_n - 1u));
		s->wq_n--;
		if (p != NULL) {
			return p;
		}
		s->dropped++;
	}
	return NULL;
}

static void wq_end_all(struct radiant_act_core *c, uint8_t state, uint8_t reason)
{
	struct radiant_act_proc *p;

	while ((p = wq_popleft(c)) != NULL) {
		radiant_act_set(c, p, state, reason, -1, -1);
	}
}

static int32_t wq_sum(struct radiant_act_core *c)
{
	struct radiant_act_shifting *s = st(c);
	int32_t sum = 0;

	for (uint8_t i = 0; i < s->wq_n; i++) {
		const struct radiant_act_proc *p = wq_at(c, i);

		if (p != NULL) {
			sum += p->data[1];
		}
	}
	return sum;
}

static bool moving(struct radiant_act_core *c)
{
	struct radiant_act_proc *m = radiant_act_motion(c);

	return m != NULL && !radiant_act_proc_terminal(m);
}

/* No gear for a step of n that ends at dest. A gear above the count (3.2: the
 * count was set lower) may still be stepped towards the range. */
static bool past_limit(struct radiant_act_core *c, int32_t dest, int32_t n)
{
	return dest < 0 || (n >= 0 && dest >= count_of(c));
}

static bool protected_gear(struct radiant_act_shifting *s, int32_t gear)
{
	return s->protection != NULL && s->protection(s->protection_user,
						      (uint8_t)gear);
}

static void ev2(struct radiant_act_core *c, uint8_t code, uint8_t slot,
		int32_t gear)
{
	const uint8_t ev[2] = { slot, (uint8_t)gear };

	(void)radiant_act_log_event(c, code, ev, sizeof(ev));
}

/* _remaining_s: whole seconds, rounded up, at most 0xFC. */
static uint8_t remaining_s(uint32_t ms)
{
	uint32_t s = (ms + 999u) / 1000u;

	return s > 0xFCu ? 0xFCu : (uint8_t)s;
}

/* _gc_gate: not configured, then a lost position, then the motion gate. */
static bool gate(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	if (count_of(c) < 0) {
		radiant_act_set(c, p, ST(BLOCKED), R(NOT_CONFIGURED), -1, -1);
		return true;
	}
	if (st(c)->position_lost) {
		radiant_act_set(c, p, ST(BLOCKED), R(POSITION_UNKNOWN), -1, -1);
		return true;
	}
	return radiant_act_motion_gate(c, p, true, false, false);
}

static void start(struct radiant_act_core *c, struct radiant_act_proc *p,
		  int32_t dest)
{
	struct radiant_act_shifting *s = st(c);
	int32_t d = dest - (int32_t)s->gear;

	c->motion = radiant_act_proc_index(c, p);
	s->target = (int16_t)dest;
	p->data[0] = dest;
	s->has_step_t = true;
	s->step_t = c->now;
	s->stop_at_next = false;
	radiant_act_set(c, p, ST(EXECUTING), R(NONE), 0,
			remaining_s((uint32_t)(d < 0 ? -d : d) * s->cfg.shift_time_ms));
}

/* do_step: a relative step adds to the target (3.9). */
static void do_step(struct radiant_act_core *c, struct radiant_act_proc *p,
		    int32_t n, bool command)
{
	struct radiant_act_shifting *s = st(c);
	int32_t base;
	int32_t dest;

	if (gate(c, p)) {
		return;
	}
	if (s->wq_n != 0u) {
		struct radiant_act_proc *last = wq_at(c, (uint8_t)(s->wq_n - 1u));

		if (last != NULL && (last->data[1] > 0) != (n > 0)) {
			/* a reverse tap: the last waiting step ends */
			s->wq_n--;
			s->target = (int16_t)(s->target - last->data[1]);
			radiant_act_set(c, last, ST(CANCELLED), R(REVERSED), -1, -1);
			radiant_act_done(c, p, ST(BASIS_ALREADY));
			return;
		}
	}
	base = s->target >= 0 ? s->target : s->gear;
	dest = base + n;
	if (past_limit(c, dest, n)) {
		/* OWNER-PENDING: forwarded-front-limit */
		/* A command at the limit (a primary's forwarded front press
		 * among them) is *rejected: out of range* and not counted on
		 * page 2; a direct press is *blocked: at limit* and counted
		 * (the model). */
		if (command) {
			radiant_act_set(c, p, ST(REJECTED), R(OUT_OF_RANGE), -1, -1);
			return;
		}
		if (n > 0) {
			s->refused_harder++;   /* wrapping (5.2) */
		} else {
			s->refused_easier++;
		}
		radiant_act_set(c, p, ST(BLOCKED), R(AT_LIMIT), -1, -1);
		return;
	}
	if (protected_gear(s, dest)) {
		ev2(c, SH(EV_PROTECTION), p->slot, dest);
		radiant_act_set(c, p, ST(BLOCKED), R(PROTECTION), -1, -1);
		return;
	}
	p->data[1] = n;
	p->executed = true;
	if (moving(c)) {
		if (s->wq_n >= s->cfg.max_waiting) {
			ev2(c, SH(EV_BUSY), p->slot, dest);
			radiant_act_set(c, p, ST(BLOCKED), R(BUSY), -1, -1);
			return;
		}
		s->wq[s->wq_n] = radiant_act_proc_index(c, p);
		s->wq_serial[s->wq_n] = p->serial;
		s->wq_n++;
		s->target = (int16_t)dest;
		radiant_act_set(c, p, ST(ACCEPTED), R(NONE), -1, -1);
		return;
	}
	start(c, p, dest);
}

/* kop_11, SET_GEAR: absolute; replaces the target, waiting steps end
 * superseded, the move in progress finishes at a gear. */
static void set_gear(struct radiant_act_core *c, struct radiant_act_proc *p,
		     int32_t g)
{
	struct radiant_act_shifting *s = st(c);
	struct radiant_act_proc *m;

	if (gate(c, p)) {
		return;
	}
	if (g != s->gear && protected_gear(s, g)) {   /* 5.4, as a step */
		ev2(c, SH(EV_PROTECTION), p->slot, g);
		radiant_act_set(c, p, ST(BLOCKED), R(PROTECTION), -1, -1);
		return;
	}
	wq_end_all(c, ST(SUPERSEDED), R(NONE));
	p->executed = true;
	m = radiant_act_motion(c);
	if (m != NULL && !radiant_act_proc_terminal(m)) {
		radiant_act_set(c, m, ST(SUPERSEDED), R(NONE), -1, -1);
		c->motion = radiant_act_proc_index(c, p);
		s->target = (int16_t)g;
		p->data[0] = g;
		p->data[1] = 0;
		/* a STOP before it ended the move it superseded, not this one */
		s->stop_at_next = false;
		radiant_act_set(c, p, ST(EXECUTING), R(NONE), -1, -1);
		return;
	}
	if (g == s->gear) {
		s->target = -1;
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return;
	}
	start(c, p, g);
}

static void do_goto(struct radiant_act_core *c, struct radiant_act_proc *p,
		    int32_t value)
{
	int n = count_of(c);

	if (n < 0) {                         /* 3.1: every shift blocked */
		radiant_act_set(c, p, ST(BLOCKED), R(NOT_CONFIGURED), -1, -1);
		return;
	}
	if (value >= n) {
		radiant_act_set(c, p, ST(REJECTED), R(OUT_OF_RANGE), -1, -1);
		return;
	}
	set_gear(c, p, value);
}

static void do_toggle(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_shifting *s = st(c);
	int32_t base;

	if (count_of(c) < 0) {               /* 3.1: every shift blocked */
		radiant_act_set(c, p, ST(BLOCKED), R(NOT_CONFIGURED), -1, -1);
		return;
	}
	if (count_of(c) != 2) {
		radiant_act_set(c, p, ST(REJECTED), R(NOT_SUPPORTED), -1, -1);
		return;
	}
	base = s->target >= 0 ? s->target : s->gear;
	/* From a gear above the count, 0 (3.2): 1 - base is no gear there. */
	set_gear(c, p, base > 0 ? 0 : 1);
}

/* The impact release's fault, the one RECOVER clears. */
static const struct radiant_act_fault impact_fault = {
	.severity = SH(FAULT_IMPACT_SEV),
	.part = SH(FAULT_IMPACT_PART),
	.failure = SH(FAULT_IMPACT_FAIL),
	.maker_code = 0xFFu,
};

/* RECOVER: re-engage after an impact release. Only the impact's own fault
 * goes (2.14): another fault, a sensor say, keeps its record and its
 * motion gate (review 01). */
static void recover(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_shifting *s = st(c);

	if (!s->position_lost) {
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return;
	}
	s->position_lost = false;
	(void)radiant_act_clear_fault(c, &impact_fault);
	p->executed = true;
	radiant_act_done(c, p, ST(BASIS_ESTIMATED));
}

static void do_trim(struct radiant_act_core *c, struct radiant_act_proc *p,
		    int32_t n)
{
	struct radiant_act_shifting *s = st(c);
	int32_t t = s->trim + n;

	if (s->cfg.trim_steps == 0u) {
		radiant_act_set(c, p, ST(REJECTED), R(NOT_SUPPORTED), -1, -1);
		return;
	}
	if (n == 0 || t > s->cfg.trim_steps || -t > s->cfg.trim_steps) {
		radiant_act_set(c, p, ST(REJECTED), R(OUT_OF_RANGE), -1, -1);
		return;
	}
	s->trim = (int8_t)t;
	put_param(c, SH(P_TRIM), t);           /* parameter 18 is the trim */
	s->trim_unsaved = true;
	s->trim_t = c->now;
	radiant_act_state_page_changed(c);
	p->executed = true;
	radiant_act_done(c, p, ST(BASIS_MEASURED));
}

/* STOP and CANCEL end a multi-gear shift at the next gear and every
 * waiting step. */
static void op_stop(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_shifting *s = st(c);

	wq_end_all(c, ST(CANCELLED), R(NONE));
	if (moving(c)) {
		int32_t dest = radiant_act_motion(c)->data[0];

		s->stop_at_next = true;
		/* the move ends at the next gear: that is the target a later
		 * step adds to (3.9) */
		if (dest != s->gear) {
			int16_t end = (int16_t)(s->gear + (dest > s->gear ? 1 : -1));

			if (s->target != end) {
				c->stop_ended = true;
			}
			s->target = end;
		}
	}
	radiant_act_done(c, p, ST(BASIS_MEASURED));
}

/* ── The group: forwarding (3.6) ────────────────────────────────────────── */

static int member_slot(struct radiant_act_shifting *s, uint8_t index)
{
	for (uint8_t i = 0; i < SH(MEMBERS); i++) {
		if (s->members[i].used && s->members[i].index == index) {
			return i;
		}
	}
	return -1;
}

/* The first member that is a front derailleur taking routed shifts: its
 * index, or 0. */
static uint8_t front_member(struct radiant_act_shifting *s)
{
	for (uint8_t i = 0; i < SH(MEMBERS); i++) {
		const struct radiant_act_shifting_member *m = &s->members[i];

		if (m->used && m->type == SH(FRONT) && m->accepts_routed) {
			return m->index;
		}
	}
	return 0;
}

/* _forward: the member's result becomes the result (3.6). */
static void forward(struct radiant_act_core *c, struct radiant_act_proc *p,
		    uint8_t index, uint8_t *body, size_t len)
{
	struct radiant_act_shifting *s = st(c);
	int mi = member_slot(s, index);
	const struct radiant_act_shifting_member *m;
	int64_t left;
	uint32_t handle = 0;
	int fi = -1;

	if (mi < 0) {
		radiant_act_set(c, p, ST(FAILED), R(MEMBER_MISSING), -1, -1);
		return;
	}
	m = &s->members[mi];
	for (uint8_t i = 0; i < SH(FORWARDS); i++) {
		if (!s->fwd[i].used) {
			fi = i;
			break;
		}
	}
	left = p->max_age_ms - (p->age0_ms + (c->now - p->arrived));
	if (left < 10) {
		left = 10;
	}
	body[len++] = (uint8_t)(ST(CR_FORWARDED) << 4);   /* the reason */
	if (fi < 0 || m->link == NULL || m->link->send == NULL ||
	    !m->link->send(m->user, body, len, left, &handle)) {
		if (fi < 0) {
			s->dropped++;
		}
		radiant_act_set(c, p, ST(FAILED), R(MEMBER_MISSING), -1, -1);
		return;
	}
	p->executed = true;
	s->fwd[fi].used = true;
	s->fwd[fi].proc = radiant_act_proc_index(c, p);
	s->fwd[fi].serial = p->serial;
	s->fwd[fi].member = (uint8_t)mi;
	s->fwd[fi].handle = handle;
	s->fwd[fi].t0 = c->now;
	s->fwd[fi].asked_again = false;
	s->fwd[fi].resent = false;
	s->nfwd++;
	radiant_act_set(c, p, ST(PENDING), R(WAIT_MEMBER), -1, -1);
}

static void tick_forwards(struct radiant_act_core *c)
{
	struct radiant_act_shifting *s = st(c);

	for (uint8_t i = 0; i < SH(FORWARDS); i++) {
		struct radiant_act_shifting_forward *f = &s->fwd[i];
		const struct radiant_act_shifting_member *m;
		struct radiant_act_proc *p;
		uint8_t state;
		uint8_t reason;

		if (!f->used) {
			continue;
		}
		p = radiant_act_proc_at(c, f->proc);
		m = &s->members[f->member];
		if (p == NULL || !p->used || p->serial != f->serial || !m->used) {
			f->used = false;
			s->nfwd--;
			s->dropped++;
			continue;
		}
		if (m->link->result != NULL &&
		    m->link->result(m->user, f->handle, &state, &reason) &&
		    radiant_act_state_terminal(state)) {
			/* OWNER-PENDING: controller-unauth-page48 */
			/* The member's *failed: restart* (its controller heard a
			 * page 48 with a new session id, unauthenticated: C2/C3)
			 * is taken as the member's result like any other. */
			f->used = false;
			s->nfwd--;
			radiant_act_set(c, p, state, reason, -1, -1);
		} else if (c->now - f->t0 >= SH(FORWARD_TIMEOUT_MS)) {
			if (!f->asked_again) {     /* once (3.6) */
				f->asked_again = true;
				f->resent = m->link->retransmit != NULL &&
					    m->link->retransmit(m->user,
								f->handle);
			}
			if (f->resent &&
			    c->now - f->t0 < 2 * SH(FORWARD_TIMEOUT_MS)) {
				continue;
			}
			f->used = false;
			s->nfwd--;
			radiant_act_set(c, p, ST(FAILED), R(TIMEOUT), -1, -1);
		}
	}
}

static bool forward_action(struct radiant_act_core *c, struct radiant_act_proc *p,
			   uint8_t action, uint8_t value, uint8_t target)
{
	uint8_t body[5];
	size_t n;
	uint8_t seq = (uint8_t)(p->number & 0xFFu);

	switch (action) {
	case RADIANT_ACT_A_STEP:
		n = radiant_act_shifting_shift_body(seq, (int8_t)value, 0xFF, body);
		break;
	case RADIANT_ACT_A_TOGGLE:
	case RADIANT_ACT_A_FRONT_TOGGLE:
		n = radiant_act_shifting_toggle_body(seq, 0xFF, body);
		break;
	case RADIANT_ACT_A_TRIM:
		n = radiant_act_shifting_trim_body(seq, (int8_t)value, 0xFF, body);
		break;
	case RADIANT_ACT_A_GOTO:
		n = radiant_act_shifting_set_gear_body(value, 0xFF, body);
		break;
	default:
		radiant_act_set(c, p, ST(REJECTED), R(NOT_SUPPORTED), -1, -1);
		return true;
	}
	forward(c, p, target, body, n);
	return true;
}

static void do_front_toggle(struct radiant_act_core *c,
			    struct radiant_act_proc *p)
{
	struct radiant_act_shifting *s = st(c);
	uint8_t front;
	uint8_t body[4];
	size_t n;

	if (s->cfg.type == SH(FRONT)) {
		do_toggle(c, p);
		return;
	}
	front = front_member(s);
	if (front == 0u) {
		radiant_act_set(c, p, ST(FAILED), R(MEMBER_MISSING), -1, -1);
		return;
	}
	n = radiant_act_shifting_toggle_body((uint8_t)(p->number & 0xFFu), 0xFF,
					     body);
	forward(c, p, front, body, n);
}

/* ── Rule 5 of 3.5: the automatic chord ─────────────────────────────────── */

bool radiant_act_shifting_auto_chord(struct radiant_act_core *c)
{
	struct radiant_act_shifting *s = st(c);
	uint8_t front = front_member(s);
	uint8_t nh = 0, ne = 0;
	uint8_t s1 = 0, c1 = 0, s2 = 0, c2 = 0;
	bool front_fn = false;
	uint8_t *e;
	int index = -1;
	uint8_t ev[3];

	if (!s->cfg.primary || param(c, SH(P_AUTO_CHORD), 1) != 1 ||
	    front == 0u || s->chord_done) {
		return false;
	}
	for (uint8_t i = 0; i < c->cfg.table_size && i < RADIANT_ACT_SLOTS; i++) {
		const struct radiant_act_slot *sl = &c->slots[i];

		if (!sl->used) {
			continue;
		}
		for (uint8_t rec = 1; rec <= 6; rec++) {
			const uint8_t *d = sl->desc[rec];

			if (((sl->desc_have >> rec) & 1u) == 0u) {
				continue;
			}
			for (uint8_t k = 1; k <= 5; k += 2) {
				uint8_t fn = d[k + 1u];

				if (d[k] == 0xFFu) {
					continue;
				}
				if (fn == SH(FN_HARDER)) {
					if (nh++ == 0u) {
						s1 = sl->index;
						c1 = d[k];
					}
				} else if (fn == SH(FN_EASIER)) {
					if (ne++ == 0u) {
						s2 = sl->index;
						c2 = d[k];
					}
				} else if (fn == SH(FN_FRONT_HARDER) ||
					   fn == SH(FN_FRONT_EASIER) ||
					   fn == SH(FN_FRONT_TOGGLE)) {
					front_fn = true;
				}
			}
		}
	}
	if (front_fn || nh != 1u || ne != 1u) {
		return false;
	}
	for (uint8_t i = 0; i < RADIANT_ACT_MAP_ENTRIES; i++) {
		if (((c->map_used >> i) & 1u) == 0u) {
			index = i;
			break;
		}
	}
	if (index < 0) {
		return false;
	}
	e = c->input_map[index];
	e[0] = (uint8_t)(s1 | (RADIANT_ACT_SEL_CONTROL << 4) |
			 (RADIANT_ACT_PAT_CHORD << 6));
	e[1] = c1;
	e[2] = (uint8_t)(c2 | ((s2 == s1 ? 15u : s2) << 4));
	e[3] = (uint8_t)(RADIANT_ACT_A_FRONT_TOGGLE | (front << 4));
	e[4] = 0xFF;
	c->map_used |= (uint16_t)(1u << index);
	s->chord_done = true;
	c->state_rev++;
	ev[0] = (uint8_t)index;
	ev[1] = 2u;
	ev[2] = RADIANT_ACT_COMPONENT;
	(void)radiant_act_log_event(c, RADIANT_ACT_EV_INPUT_MAP_CHANGED, ev, 3);
	if (c->io.nvm_write != NULL) {
		(void)c->io.nvm_write(c->io.user, RADIANT_ACT_NVM_INPUT_MAP,
				      (uint8_t)index);
	}
	return true;
}

int radiant_act_shifting_attach_member(struct radiant_act_core *c,
				       uint8_t index, uint8_t type,
				       bool accepts_routed,
				       const struct radiant_act_shifting_link *link,
				       void *user)
{
	struct radiant_act_shifting *s = st(c);
	int i = member_slot(s, index);

	if (index == 0u || index > 15u || link == NULL) {
		return -EINVAL;
	}
	if (i < 0) {
		for (uint8_t k = 0; k < SH(MEMBERS); k++) {
			if (!s->members[k].used) {
				i = k;
				break;
			}
		}
	}
	if (i < 0) {
		return -ENOMEM;
	}
	s->members[i].used = true;
	s->members[i].index = index;
	s->members[i].type = type;
	s->members[i].accepts_routed = accepts_routed;
	s->members[i].link = link;
	s->members[i].user = user;
	(void)radiant_act_shifting_auto_chord(c);
	return 0;
}

void radiant_act_shifting_detach_member(struct radiant_act_core *c,
					uint8_t index)
{
	struct radiant_act_shifting *s = st(c);
	int i = member_slot(s, index);

	if (i >= 0) {
		/* its forwards end at their timeout (no result can come) */
		for (uint8_t k = 0; k < SH(FORWARDS); k++) {
			struct radiant_act_shifting_forward *f = &s->fwd[k];
			struct radiant_act_proc *p;

			if (!f->used || f->member != (uint8_t)i) {
				continue;
			}
			f->used = false;
			s->nfwd--;
			p = radiant_act_proc_at(c, f->proc);
			if (p != NULL && p->serial == f->serial) {
				radiant_act_set(c, p, ST(FAILED), R(MEMBER_MISSING),
						-1, -1);
			}
		}
		memset(&s->members[i], 0, sizeof(s->members[i]));
	}
}

void radiant_act_shifting_set_primary_slot(struct radiant_act_core *c,
					   uint8_t slot)
{
	c->primary_slot = slot;
}

void radiant_act_shifting_hear_member(struct radiant_act_core *c,
				      radiant_act_ms_t now,
				      const uint8_t page1[8], int64_t age_ms)
{
	struct radiant_act_shifting *s = st(c);

	s->has_heard = true;
	s->heard_gear = page1[2];
	s->heard_count = page1[4];
	s->heard_t = now - age_ms;
}

int radiant_act_shifting_front_trim(struct radiant_act_core *c,
				    radiant_act_ms_t now)
{
	struct radiant_act_shifting *s = st(c);
	int64_t timeout = param(c, RADIANT_ACT_P_LISTEN_TIMEOUT, 0);

	if (!s->has_heard || s->heard_gear >= 0xFEu) {
		return -1;                     /* a rear that lost its gear */
	}
	timeout = 10 * (timeout != 0 ? timeout : 200);
	if (now - s->heard_t > timeout) {
		return -1;
	}
	return s->heard_gear;
}

/* ── Hooks ──────────────────────────────────────────────────────────────── */

static bool validate(struct radiant_act_core *c, struct radiant_act_proc *p,
		     uint8_t *state, uint8_t *reason)
{
	struct radiant_act_shifting *s = st(c);
	const struct radiant_act_fields *f = &p->f;
	int n = count_of(c);
	int32_t v = (f->present >> 1) & 1u ? f->p[1] : 0;

	*state = ST(REJECTED);
	*reason = R(OUT_OF_RANGE);
	switch (p->opcode) {
	case SH(OP_SHIFT):
		return v == 0 || v > s->cfg.max_per_command ||
		       -v > s->cfg.max_per_command;
	case SH(OP_TRIM):
		return v == 0 || s->trim + v > s->cfg.trim_steps ||
		       -(s->trim + v) > s->cfg.trim_steps;
	case SH(OP_SET_GEAR):
		return n >= 0 && f->p[0] >= n;
	case SH(OP_TOGGLE):
		if (n >= 0 && n != 2) {
			p->opcode_unknown = true;
			*reason = R(NOT_SUPPORTED);
			return true;
		}
		return false;
	default:
		return false;
	}
}

/* Gear count and the maximum shifts per hold: 1 to declaration 16 byte 4;
 * the trim offset: within declaration 19 byte 2, and only with trim (5.5). */
static bool validate_parameter(struct radiant_act_core *c, uint8_t pid,
			       int64_t value, uint8_t *state, uint8_t *reason)
{
	struct radiant_act_shifting *s = st(c);

	*state = ST(REJECTED);
	if ((pid == SH(P_GEAR_COUNT) || pid == SH(P_MAX_PER_HOLD)) &&
	    (value < 1 || value > s->cfg.max_gears)) {
		*reason = R(OUT_OF_RANGE);
		return true;
	}
	if (pid == SH(P_TRIM)) {
		if (s->cfg.trim_steps == 0u) {
			*reason = R(NOT_SUPPORTED);
			return true;
		}
		if (value > s->cfg.trim_steps || -value > s->cfg.trim_steps) {
			*reason = R(OUT_OF_RANGE);
			return true;
		}
	}
	return false;
}

static void on_parameter(struct radiant_act_core *c, uint8_t pid)
{
	if (pid == SH(P_TRIM)) {
		st(c)->trim = (int8_t)param(c, SH(P_TRIM), 0);
		st(c)->trim_unsaved = false;   /* the core stores a set value */
		radiant_act_state_page_changed(c);
	} else if (pid == SH(P_LOW_BATTERY)) {
		c->cfg.low_battery = (uint8_t)param(c, SH(P_LOW_BATTERY), 10);
	}
}

static void list_param(struct radiant_act_core *c, uint8_t pid, uint8_t index,
		       uint8_t *out, uint8_t len)
{
	const struct radiant_act_shifting_config *g = &st(c)->cfg;

	if (pid == SH(P_GEAR_TABLE) && g->table != NULL && index < g->table_n &&
	    len >= 5u) {
		out[0] = index;
		out[1] = g->table_n;
		out[2] = g->table[index].value_kind;
		out[3] = lo(g->table[index].value);
		out[4] = hi(g->table[index].value);
	}
}

static bool handle(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	switch (p->opcode) {
	case SH(OP_SHIFT):
		do_step(c, p, p->f.p[1], true);
		return true;
	case SH(OP_SET_GEAR):
		set_gear(c, p, p->f.p[0]);
		return true;
	case SH(OP_TOGGLE):
		do_toggle(c, p);
		return true;
	case SH(OP_RECOVER):
		recover(c, p);
		return true;
	case SH(OP_TRIM):
		do_trim(c, p, p->f.p[1]);
		return true;
	case OP(STOP):
	case OP(CANCEL):
		op_stop(c, p);
		return true;
	default:
		return false;
	}
}

static bool action(struct radiant_act_core *c, struct radiant_act_proc *p,
		   uint8_t act, int32_t value)
{
	switch (act) {
	case RADIANT_ACT_A_STEP:
		do_step(c, p, value, false);
		return true;
	case RADIANT_ACT_A_GOTO:
		do_goto(c, p, value);
		return true;
	case RADIANT_ACT_A_TOGGLE:
		do_toggle(c, p);
		return true;
	case RADIANT_ACT_A_TRIM:
		do_trim(c, p, value);
		return true;
	case RADIANT_ACT_A_STOP:
		op_stop(c, p);
		return true;
	case RADIANT_ACT_A_FRONT_TOGGLE:
		do_front_toggle(c, p);
		return true;
	default:
		return false;
	}
}

/* The default map (3.5). */
static bool default_action(struct radiant_act_core *c, uint8_t slot,
			   uint8_t control, uint8_t function, uint8_t *act,
			   uint8_t *value)
{
	struct radiant_act_shifting *s = st(c);
	const struct radiant_act_slot *sl = radiant_act_slot_of(c, slot);
	uint8_t front;

	(void)control;
	if (function == RADIANT_ACT_FN_UNASSIGNED && sl != NULL) {
		uint8_t side = (sl->desc_have & 1u) ? (sl->desc[0][2] & 3u) : 0u;

		if (side == SH(SIDE_LEFT)) {
			function = SH(FN_EASIER);
		} else if (side == SH(SIDE_RIGHT)) {
			function = SH(FN_HARDER);
		}
	}
	switch (function) {
	case SH(FN_HARDER):
		*act = RADIANT_ACT_A_STEP;
		*value = 1;
		return true;
	case SH(FN_EASIER):
		*act = RADIANT_ACT_A_STEP;
		*value = 0xFF;
		return true;
	case SH(FN_FRONT_HARDER):
	case SH(FN_FRONT_EASIER):
	case SH(FN_FRONT_TOGGLE):
		front = front_member(s);
		if (s->cfg.type != SH(FRONT) && !(s->cfg.primary && front != 0u)) {
			return false;
		}
		if (function == SH(FN_FRONT_TOGGLE)) {
			*act = RADIANT_ACT_A_TOGGLE;
			*value = 0xFF;
		} else {
			*act = RADIANT_ACT_A_STEP;
			*value = function == SH(FN_FRONT_HARDER) ? 1u : 0xFFu;
		}
		if (s->cfg.type != SH(FRONT)) {
			*act = (uint8_t)(*act | (front << 4));
		}
		return true;
	case SH(FN_ADJUST):
		*act = RADIANT_ACT_A_TRIM;
		*value = 0;
		return true;
	default:
		return false;
	}
}

/* A default front action names its member in the high nibble. */
static void act_entry(struct radiant_act_core *c, struct radiant_act_entry *e)
{
	(void)c;
	if ((e->action >> 4) != 0u && e->target == 0u) {
		e->target = e->action >> 4;
		e->action &= 0x0Fu;
	}
}

static bool input_without_action(struct radiant_act_core *c,
				 struct radiant_act_proc *p,
				 const struct radiant_act_gesture *g)
{
	const uint8_t ev[4] = { g->slot, g->control, g->function,
				RADIANT_ACT_PAT_PRESS };

	(void)radiant_act_log_event(c, SH(EV_NO_ACTION), ev, sizeof(ev));
	radiant_act_done(c, p, ST(BASIS_ALREADY));
	return true;
}

/* (hold delay, repeat interval, max per hold, chord window, long press,
 * double window): parameters 19-25. */
static void input_timing(struct radiant_act_core *c, uint32_t t[6])
{
	t[0] = (uint32_t)(10 * param(c, SH(P_HOLD_DELAY), 50));
	t[1] = (uint32_t)(10 * param(c, SH(P_REPEAT), 20));
	t[2] = (uint32_t)param(c, SH(P_MAX_PER_HOLD), 3);
	t[3] = (uint32_t)(10 * param(c, SH(P_CHORD_WINDOW), 6));
	t[4] = (uint32_t)(10 * param(c, SH(P_LONG_PRESS), 50));
	t[5] = (uint32_t)(10 * param(c, SH(P_DOUBLE), 30));
}

static bool can_repeat(struct radiant_act_core *c)
{
	return !moving(c) && st(c)->wq_n == 0u;
}

static bool forwardable(struct radiant_act_core *c, uint8_t opcode)
{
	(void)c;
	return opcode == SH(OP_SHIFT) || opcode == SH(OP_SET_GEAR) ||
	       opcode == SH(OP_TOGGLE) || opcode == SH(OP_TRIM) ||
	       opcode == OP(INPUT);
}

static void on_set(struct radiant_act_core *c, struct radiant_act_proc *p,
		   bool was_terminal)
{
	(void)p;
	(void)was_terminal;
	maybe_notify(c);
}

static void on_mode_changed(struct radiant_act_core *c)
{
	maybe_notify(c);
}

/* Page 2's counters and its automatic-shift flag restart at 0 only with a
 * new session id (5.2, encoding rule 1). */
static void on_new_session(struct radiant_act_core *c)
{
	struct radiant_act_shifting *s = st(c);

	/* Parameter 26 is the battery threshold of section 6 rule 2, and starts
	 * at the maker's. The first session runs in radiant_act_core_init(),
	 * after the table's defaults and before an app restores its values. */
	if (!s->low_battery_set) {
		s->low_battery_set = true;
		put_param(c, SH(P_LOW_BATTERY), c->cfg.low_battery);
	}
	s->refused_easier = 0;
	s->refused_harder = 0;
	s->failed = 0;
	c->decision_reason = RADIANT_ACT_DR_NONE;
}

/* A restart without retained state: no move, waiting step, target or
 * forwarding outlives the session (actuator 9). */
static void on_drop_procedures(struct radiant_act_core *c)
{
	struct radiant_act_shifting *s = st(c);

	s->wq_n = 0;
	memset(s->fwd, 0, sizeof(s->fwd));
	s->nfwd = 0;
	s->target = -1;
	s->has_step_t = false;
	s->stop_at_next = false;
}

/* A fault ends every waiting step (3.9). */
static void on_fault(struct radiant_act_core *c, const struct radiant_act_fault *f)
{
	if (f->severity != 0u) {
		wq_end_all(c, ST(BLOCKED), R(FAULT));
	}
}

static void on_description(struct radiant_act_core *c, struct radiant_act_slot *sl)
{
	(void)sl;
	(void)radiant_act_shifting_auto_chord(c);
}

static uint8_t gear_source(struct radiant_act_core *c,
			   const struct radiant_act_proc *p)
{
	if (p->slot == RADIANT_ACT_COMPONENT) {
		return SH(GS_AUTOMATION);
	}
	if (p->reason_class == ST(CR_FORWARDED) && p->slot == c->primary_slot) {
		return SH(GS_PRIMARY);
	}
	if (p->opcode == OP(INPUT)) {
		return p->slot == RADIANT_ACT_LOCAL ? SH(GS_LOCAL) : SH(GS_LEVER);
	}
	return SH(GS_COMMAND);
}

static void pick_next(struct radiant_act_core *c)
{
	struct radiant_act_shifting *s = st(c);
	struct radiant_act_proc *nxt;

	while ((nxt = wq_popleft(c)) != NULL) {
		int32_t dest = (int32_t)s->gear + nxt->data[1];

		if (nxt->age0_ms + (c->now - nxt->arrived) > nxt->max_age_ms) {
			radiant_act_set(c, nxt, ST(EXPIRED), R(NONE), -1, -1);
			continue;
		}
		if (nxt->rank < RADIANT_ACT_RANK_RIDER &&
		    radiant_act_override_active(c)) {
			radiant_act_set(c, nxt, ST(BLOCKED), R(OVERRIDDEN), -1, -1);
			continue;
		}
		if (protected_gear(s, dest)) {
			ev2(c, SH(EV_PROTECTION), nxt->slot, dest);
			radiant_act_set(c, nxt, ST(BLOCKED), R(PROTECTION), -1, -1);
			continue;
		}
		if (past_limit(c, dest, nxt->data[1])) {
			radiant_act_set(c, nxt, ST(BLOCKED), R(AT_LIMIT), -1, -1);
			continue;
		}
		if (gate(c, nxt)) {             /* 3.9: checked again */
			continue;
		}
		start(c, nxt, dest);
		/* The target stays the aggregate of what still waits (3.9). */
		s->target = (int16_t)(dest + wq_sum(c));
		return;
	}
	s->target = -1;
}

static void tick_kind(struct radiant_act_core *c)
{
	struct radiant_act_shifting *s = st(c);
	struct radiant_act_proc *m;

	tick_forwards(c);
	m = radiant_act_motion(c);
	if (m == NULL || radiant_act_proc_terminal(m) || !s->has_step_t) {
		if (m != NULL && radiant_act_proc_terminal(m)) {
			c->motion = NO_PROC;
		}
		return;
	}
	while (c->now - s->step_t >= (int64_t)s->cfg.shift_time_ms) {
		int32_t dest = m->data[0];

		if (s->gear == dest) {
			break;
		}
		s->gear = (uint8_t)(dest > s->gear ? s->gear + 1 : s->gear - 1);
		s->gear_source = gear_source(c, m);
		s->shift_count = (uint8_t)((s->shift_count + 1u) & 0x0Fu);
		s->step_t += s->cfg.shift_time_ms;
		radiant_act_state_page_changed(c);
		if (s->stop_at_next) {
			radiant_act_set(c, m, ST(CANCELLED), R(NONE), -1, -1);
			c->motion = NO_PROC;
			s->has_step_t = false;
			/* a step that came after the STOP follows if still
			 * fresh (3.9); with none, no target */
			pick_next(c);
			return;
		}
	}
	if (s->gear == m->data[0]) {
		s->has_step_t = false;
		c->motion = NO_PROC;
		radiant_act_set(c, m, ST(COMPLETED),
				s->cfg.measured ? ST(BASIS_MEASURED)
						: ST(BASIS_ASSUMED),
				-1, -1);
		pick_next(c);
	}
}

/* 5.5: the trim is stored once no TRIM came for a while, not at each step. */
static void trim_save(struct radiant_act_core *c)
{
	struct radiant_act_shifting *s = st(c);

	if (!s->trim_unsaved || c->now - s->trim_t < SH(TRIM_SAVE_MS)) {
		return;
	}
	s->trim_unsaved = false;
	if (c->io.nvm_write != NULL) {
		(void)c->io.nvm_write(c->io.user, RADIANT_ACT_NVM_PARAMS,
				      SH(P_TRIM));
	}
}

static void tick(struct radiant_act_core *c)
{
	tick_kind(c);
	trim_save(c);
	maybe_notify(c);
}

/* ── Pages ──────────────────────────────────────────────────────────────── */

void radiant_act_shifting_page1_raw(struct radiant_act_core *c, uint8_t out[8])
{
	struct radiant_act_shifting *s = st(c);
	struct radiant_act_shifting_p1 p;
	uint8_t last_state;
	uint8_t last_slot;
	int n = count_of(c);
	bool hold = false;

	for (uint8_t i = 0; i < RADIANT_ACT_GESTURES; i++) {
		const struct radiant_act_gesture *g = &c->gestures[i];

		if (g->used && !g->has_released && g->steps != 0u) {
			hold = true;
			break;
		}
	}
	radiant_act_last(c, &last_state, &last_slot);
	p.seq = c->seq;
	p.mode = c->mode;
	/* 5.2 byte 2: 0xFE not available (the position was lost) */
	p.gear = s->position_lost ? 0xFEu : s->gear;
	p.requested_gear = s->target >= 0 ? (uint8_t)s->target : 0xFFu;
	p.gear_count = n >= 0 ? (uint8_t)n : 0xFFu;
	p.basis = s->position_lost ? 3u
				   : (s->cfg.measured ? ST(BASIS_MEASURED)
						      : ST(BASIS_ASSUMED));
	p.moving = moving(c);
	p.fault = radiant_act_fault_bit(c);
	p.rider_override = radiant_act_override_active(c);
	p.request_present = s->target >= 0;
	p.hold_active = hold;
	p.shift_count = s->shift_count;
	p.last_procedure = last_state;
	radiant_act_shifting_p1_encode(&p, out);
}

void radiant_act_shifting_page2_raw(struct radiant_act_core *c, uint8_t out[8])
{
	struct radiant_act_shifting *s = st(c);
	struct radiant_act_shifting_p2 p = {
		.seq = c->seq,
		.automatic_seen = c->decision_reason != RADIANT_ACT_DR_NONE,
		/* byte 2: 0x82 when there is no trim (5.2) */
		.trim = s->cfg.trim_steps != 0u ? s->trim : (int8_t)-126,
		.refused_easier = s->refused_easier,
		.refused_harder = s->refused_harder,
		.failed = s->failed,
		.decision_reason = c->decision_reason,
		.source = s->gear_source,
	};

	radiant_act_shifting_p2_encode(&p, out);
}

static void page1(struct radiant_act_core *c, uint8_t out[8])
{
	uint8_t p[8];

	radiant_act_shifting_page1_raw(c, p);
	memcpy(&out[1], &p[1], 6);   /* byte 7 is the core's */
}

static bool kind_page(struct radiant_act_core *c, uint8_t page, uint8_t out[8])
{
	if (page == 2u) {
		radiant_act_shifting_page2_raw(c, out);
		return true;
	}
	return false;
}

static uint8_t rotation(struct radiant_act_core *c, uint32_t n)
{
	(void)c;
	return n % 8u == 4u ? 2u : 1u;
}

int radiant_act_shifting_data(struct radiant_act_core *c, uint8_t *out,
			      size_t cap)
{
	uint8_t p1[8];
	uint8_t p2[8];
	struct radiant_act_shifting_data d;

	radiant_act_shifting_page1_raw(c, p1);
	radiant_act_shifting_page2_raw(c, p2);
	memset(&d, 0, sizeof(d));
	d.flags = SH(DATA_F_COUNTERS);
	d.mode = c->mode;
	d.gear = p1[2];
	d.requested_gear = p1[3];
	d.gear_count = p1[4];
	d.state = p1[5] & 0x7Fu;
	d.shift_count = p1[6] & 0x0Fu;
	d.last_procedure = p1[6] >> 4;
	(void)radiant_act_shifting_p2_decode(p2, &d.counters);
	return radiant_act_shifting_data_encode(&d, out, cap);
}

/* Declarations: 16, 17, then 19 with trim, then 18 per gear table entry. */
static bool declaration(struct radiant_act_core *c, uint8_t i, uint8_t out[8])
{
	const struct radiant_act_shifting_config *g = &st(c)->cfg;
	uint8_t first18 = g->trim_steps != 0u ? 3u : 2u;

	if (i == 0u) {
		struct radiant_act_shifting_decl16 d = {
			.type = g->type,
			.capabilities = (uint8_t)((g->stationary_shift ? 1u : 0u) |
						  (g->local_control ? 4u : 0u) |
						  (g->primary ? 8u : 0u) | 0x10u |
						  (g->accepts_routed ? 0x20u : 0u)),
			.max_gears = g->max_gears,
			.max_per_command = g->max_per_command,
			.shift_time_ms = g->shift_time_ms,
		};

		radiant_act_shifting_decl16_encode(&d, out);
		return true;
	}
	if (i == 1u) {
		struct radiant_act_shifting_decl17 d = {
			.wake_sources = 0x13u, .awake_10s = 180u,
			.keepalive_10ms = 10u, .max_waiting = g->max_waiting,
			.standby_5ms = 50u,
		};

		radiant_act_shifting_decl17_encode(&d, out);
		return true;
	}
	if (i == 2u && g->trim_steps != 0u) {
		radiant_act_shifting_decl19_encode(g->trim_steps, 0xFFFDu, out);
		return true;
	}
	if (g->table != NULL && i >= first18 && i - first18 < g->table_n) {
		uint8_t k = (uint8_t)(i - first18);

		radiant_act_shifting_decl18_encode(k, g->table_n,
						   g->table[k].value_kind,
						   g->table[k].value, out);
		return true;
	}
	return false;
}

/* GearChanger.motion_survives: a shift in motion when the lock, a fault or
 * a low battery arrives finishes (owner ruling 2026-12-19, the least
 * damage): it lasts a few hundred ms, and a derailleur stopped between two
 * sprockets drops or skips the chain. A manufacturer may say otherwise
 * (radiant_act_motion_policy). New shifts are still refused. */
static bool motion_survives(struct radiant_act_core *c,
			    const struct radiant_act_proc *p, uint8_t reason)
{
	(void)c;
	(void)p;
	(void)reason;
	return true;
}

static const uint8_t gc_teach[][2] = {
	{ RADIANT_ACT_A_STEP, 1 },             /* harder */
	{ RADIANT_ACT_A_STEP, 0xFF },          /* easier */
	{ RADIANT_ACT_A_FRONT_TOGGLE, 0xFF },  /* front toggle */
	{ RADIANT_ACT_A_TRIM, 0 },             /* adjust */
	{ RADIANT_ACT_A_NOTHING, 0xFF },       /* none */
};

const struct radiant_act_kind_ops radiant_act_shifting_ops = {
	.kind_op_class = { CLS(MOTION), CLS(MOTION), CLS(MOTION), CLS(MOTION),
			   CLS(MODE) },
	.kind_layouts = { &shift_layout, &one_layout, &one_layout,
			  &recover_layout, &shift_layout },
	.params = gc_params,
	.nparams = NPARAMS,
	.teach_list = gc_teach,
	.nteach = 5,
	.keepalive_ms = 100,
	.standby_interval_ms = 250,
	.validate = validate,
	.validate_parameter = validate_parameter,
	.handle = handle,
	.action = action,
	.forward_action = forward_action,
	.input_without_action = input_without_action,
	.act_entry = act_entry,
	.default_action = default_action,
	.input_timing = input_timing,
	.can_repeat = can_repeat,
	.forwardable = forwardable,
	.motion_survives = motion_survives,
	.on_mode_changed = on_mode_changed,
	.on_parameter = on_parameter,
	.on_new_session = on_new_session,
	.on_drop_procedures = on_drop_procedures,
	.on_fault = on_fault,
	.on_description = on_description,
	.on_set = on_set,
	.tick = tick,
	.list_param = list_param,
	.page1 = page1,
	.kind_page = kind_page,
	.rotation = rotation,
	.declaration = declaration,
};

/* ── The gear changer's own actions ─────────────────────────────────────── */

void radiant_act_shifting_impact(struct radiant_act_core *c, radiant_act_ms_t now)
{
	struct radiant_act_shifting *s = st(c);
	struct radiant_act_proc *m = radiant_act_motion(c);
	struct radiant_act_proc *p;

	c->now = now;
	s->position_lost = true;
	if (m != NULL && !radiant_act_proc_terminal(m)) {
		/* page 2 byte 5: a shift that started and did not reach its gear */
		s->failed++;
	}
	while ((p = wq_popleft(c)) != NULL) {
		radiant_act_set(c, p, ST(FAILED), R(POSITION_UNKNOWN), -1, -1);
	}
	if (m != NULL) {
		radiant_act_set(c, m, ST(FAILED), R(POSITION_UNKNOWN), -1, -1);
	}
	c->motion = NO_PROC;
	s->target = -1;
	radiant_act_raise_fault(c, &impact_fault, true);
}

bool radiant_act_shifting_automatic(struct radiant_act_core *c,
				    radiant_act_ms_t now, uint8_t gear,
				    uint8_t reason)
{
	struct radiant_act_shifting *s = st(c);
	struct radiant_act_proc *p;
	struct radiant_act_proc *m;
	uint8_t before;
	uint8_t ev[3];
	int n = count_of(c);

	c->now = now;
	if (c->mode != ST(MODE_AUTOMATIC) || c->teach ||
	    radiant_act_override_active(c) ||
	    n < 0 || gear >= n) {
		return false;
	}
	/* Section 6: the guards hold whoever decides. */
	if (s->position_lost || c->locked || radiant_act_fault_bit(c) ||
	    radiant_act_battery_low(c) || protected_gear(s, gear)) {
		return false;
	}
	before = s->gear;
	p = radiant_act_proc_new(c);
	p->slot = RADIANT_ACT_COMPONENT;
	p->opcode = SH(OP_SET_GEAR);
	p->f.opcode = SH(OP_SET_GEAR);
	p->f.p[0] = gear;
	p->f.present = 1u;
	p->cls = CLS(MOTION);
	p->transport = RADIANT_ACT_TRANSPORT_RADIANT;
	p->arrived = c->now;
	p->reported = true;
	p->rank = RADIANT_ACT_RANK_AUTOMATION;
	/* An absolute change, as SET_GEAR (3.9). */
	wq_end_all(c, ST(SUPERSEDED), R(NONE));
	m = radiant_act_motion(c);
	if (m != NULL && !radiant_act_proc_terminal(m)) {
		radiant_act_set(c, m, ST(SUPERSEDED), R(NONE), -1, -1);
	}
	start(c, p, gear);
	c->decision_reason = reason;
	c->has_target_rank = true;
	c->target_rank = RADIANT_ACT_RANK_AUTOMATION;
	ev[0] = reason;
	ev[1] = before;
	ev[2] = gear;
	(void)radiant_act_log_event(c, RADIANT_ACT_EV_AUTOMATIC_CHANGE, ev, 3);
	return true;
}

/* ── Set-up ─────────────────────────────────────────────────────────────── */

void radiant_act_shifting_config_defaults(struct radiant_act_shifting_config *gc)
{
	memset(gc, 0, sizeof(*gc));
	gc->type = SH(REAR);
	gc->max_gears = 12;
	gc->max_per_command = 3;
	gc->shift_time_ms = 60;
	gc->max_waiting = 2;
	gc->recover = true;
	gc->stationary_shift = true;
	gc->gear_count = 0xFF;
}

int radiant_act_shifting_init(struct radiant_act_shifting *s,
			      const struct radiant_act_shifting_config *gc)
{
	if (gc->max_gears == 0u || gc->max_gears > 252u ||
	    gc->max_waiting == 0u || gc->max_waiting > SH(WAITING_MAX) || gc->shift_time_ms == 0u ||
	    (gc->gear_count != 0xFFu &&
	     (gc->gear_count == 0u || gc->gear_count > gc->max_gears)) ||
	    gc->trim_steps > 127u || (gc->table == NULL && gc->table_n != 0u) ||
	    gc->table_n > 252u) {
		return -EINVAL;
	}
	memset(s, 0, sizeof(*s));
	s->cfg = *gc;
	s->gear = gc->gear;
	s->target = -1;
	s->gear_source = SH(GS_NONE);
	return 0;
}

void radiant_act_shifting_configure(const struct radiant_act_shifting_config *gc,
				    struct radiant_act_config *cfg)
{
	cfg->kind = RADIANT_ACT_KIND_GEAR_CHANGER;
	cfg->modes = (1u << ST(MODE_MANUAL)) | (1u << ST(MODE_AUTOMATIC)) |
		     (1u << ST(MODE_SERVICE));
	cfg->moving = true;
	/* Stop, Cancel, Input and Teach (the model's command set) */
	cfg->motion_ops_20 = (uint16_t)(1u << (OP(TEACH) - 0x20u));
	cfg->kind_ops = (uint16_t)(0x07u | (gc->recover ? 0x08u : 0u) |
				   (gc->trim_steps != 0u ? 0x10u : 0u));
	cfg->relative_kind_ops = 0x15u;   /* SHIFT, TOGGLE, TRIM */
	cfg->features = RADIANT_ACT_FB_PARAMETERS | RADIANT_ACT_FB_HISTORY |
			SH(FB_CHORD) | SH(FB_MAP) | SH(FB_TEACH) |
			(gc->trim_steps != 0u ? SH(FB_TRIM) : 0u) |
			(gc->primary ? SH(FB_PRIMARY) : 0u) |
			(gc->local_control ? SH(FB_LOCAL) : 0u) |
			(gc->recover ? SH(FB_RECOVER) : 0u) |
			(gc->table != NULL ? SH(FB_GEAR_TABLE) : 0u);
	cfg->latency_radiant = ST(LATENCY_A);
	cfg->latency_ble = ST(LATENCY_B);
	memset(cfg->room, 0, sizeof(cfg->room));
	cfg->room[RADIANT_ACT_ROLE_RIDER] = 2;
	cfg->room[RADIANT_ACT_ROLE_CONFIG_APP] = 1;
}

void radiant_act_shifting_start(struct radiant_act_core *c)
{
	struct radiant_act_shifting *s = st(c);
	int64_t trim = param(c, SH(P_TRIM), 0);

	/* A stored trim beyond the steps is from firmware with other steps, so
	 * its size means nothing here: neutral. */
	if (trim > s->cfg.trim_steps || -trim > s->cfg.trim_steps) {
		trim = 0;
	}
	s->trim = (int8_t)trim;
	put_param(c, SH(P_TRIM), trim);
	/* A value restored from storage (a configuration app's) is kept. */
	if (s->cfg.gear_count != 0xFFu &&
	    !radiant_act_param(c, SH(P_GEAR_COUNT), NULL)) {
		put_param(c, SH(P_GEAR_COUNT), s->cfg.gear_count);
	}
	/* the guards use the threshold parameter 26 shows, a restored one too */
	on_parameter(c, SH(P_LOW_BATTERY));
}

/* ── The stock 0x22 leader beside the kind (section 9) ──────────────────── */

static void leader_side(const uint8_t p1[8], const uint8_t *p2, uint8_t limit,
			uint8_t unknown, uint8_t *gear, uint8_t *total,
			uint8_t *in, uint8_t *out, uint8_t *fail)
{
	uint8_t n = p1[4];
	uint8_t g = p1[2];

	if (n == 0u || n == 0xFFu || n > limit) {
		*total = 0u;
		*gear = unknown;
	} else {
		*total = n;
		*gear = g < n ? g : unknown;
	}
	if (p2 != NULL) {
		*in = p2[3] & 0x0Fu;
		*out = p2[4] & 0x0Fu;
		*fail = p2[5] & 0x0Fu;
	}
}

void radiant_act_shifting_leader_fill(uint8_t own_type, uint8_t trim_steps,
				      const uint8_t own_p1[8],
				      const uint8_t own_p2[8],
				      const uint8_t *member_p1,
				      const uint8_t *member_p2,
				      struct radiant_act_shifting_leader *out)
{
	bool front = own_type == RADIANT_ACT_SHIFTING_FRONT;
	struct radiant_act_shifting_leader l = {
		.gear_rear = 31u,
		.gear_front = 7u,
	};
	int8_t trim = (int8_t)own_p2[2];

	if (front) {
		leader_side(own_p1, own_p2, 7u, 7u, &l.gear_front, &l.total_front,
			    &l.invalid_in_front, &l.invalid_out_front,
			    &l.fail_front);
		if (member_p1 != NULL) {
			leader_side(member_p1, member_p2, 31u, 31u, &l.gear_rear,
				    &l.total_rear, &l.invalid_in_rear,
				    &l.invalid_out_rear, &l.fail_rear);
		}
	} else {
		leader_side(own_p1, own_p2, 31u, 31u, &l.gear_rear, &l.total_rear,
			    &l.invalid_in_rear, &l.invalid_out_rear, &l.fail_rear);
		if (member_p1 != NULL) {
			leader_side(member_p1, member_p2, 7u, 7u, &l.gear_front,
				    &l.total_front, &l.invalid_in_front,
				    &l.invalid_out_front, &l.fail_front);
		}
	}
	if (trim_steps != 0u && own_p2[2] != 0x82u) {
		int idx = trim + (int)trim_steps;
		uint8_t max = (uint8_t)(2u * (trim_steps > 127u ? 127u : trim_steps));

		idx = idx < 0 ? 0 : (idx > max ? max : idx);
		l.trim = true;
		if (front) {
			l.max_front = max;
			l.trim_front = (uint8_t)idx;
		} else {
			l.max_rear = max;
			l.trim_rear = (uint8_t)idx;
		}
	}
	*out = l;
}

void radiant_act_shifting_leader(struct radiant_act_core *c,
				 const uint8_t *member_p1,
				 const uint8_t *member_p2,
				 struct radiant_act_shifting_leader *out)
{
	struct radiant_act_shifting *s = st(c);
	uint8_t p1[8];
	uint8_t p2[8];

	radiant_act_shifting_page1_raw(c, p1);
	radiant_act_shifting_page2_raw(c, p2);
	radiant_act_shifting_leader_fill(s->cfg.type, s->cfg.trim_steps, p1, p2,
					 member_p1, member_p2, out);
}

void radiant_act_shifting_leader_pack(const struct radiant_act_shifting_leader *l,
				      uint8_t out[RADIANT_ACT_SHIFTING_LEADER_BYTES])
{
	const uint8_t v[RADIANT_ACT_SHIFTING_LEADER_BYTES] = {
		l->gear_rear, l->gear_front, l->total_rear, l->total_front,
		l->invalid_in_rear, l->invalid_out_rear, l->invalid_in_front,
		l->invalid_out_front, l->fail_rear, l->fail_front,
		l->trim ? 1u : 0u, l->max_rear, l->max_front, l->trim_rear,
		l->trim_front,
	};

	memcpy(out, v, sizeof(v));
}

bool radiant_act_shifting_leader_event(const uint8_t page34[8], uint8_t *type,
				       uint8_t *id)
{
	struct radiant_act_p34 e;

	if (page34 == NULL || radiant_act_p34_decode(page34, &e) != 0 ||
	    e.code != RADIANT_ACT_SHIFTING_EV_NO_ACTION ||
	    e.data[2] < 0x01u || e.data[2] > 0x08u) {
		return false;
	}
	switch (e.data[3]) {
	case RADIANT_ACT_PAT_PRESS:
		*type = 0u;
		break;
	case RADIANT_ACT_PAT_DOUBLE:
		*type = 1u;
		break;
	case RADIANT_ACT_PAT_LONG:
		*type = 2u;
		break;
	default:
		return false;
	}
	*id = e.data[2];
	return true;
}
