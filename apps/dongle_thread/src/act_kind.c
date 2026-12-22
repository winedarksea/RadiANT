/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind.c - the kind table, the common commands, the names of
 * states and reasons, and the JSON and record helpers (act_kind.h).
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md
 * sections 7, 12 and 15; docs/radiant-future-components.md section 2.5).
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <radiant/radiant_bridge.h>

#include "act_kind.h"

/* ── The kinds ──────────────────────────────────────────────────────────── */

/* One line per kind file. */
const struct act_kind *const act_kind_table[] = {
	&act_kind_dropper,
	&act_kind_suspension,
	&act_kind_brake,
	&act_kind_aero,
	&act_kind_tire,
	&act_kind_strength,
	&act_kind_fan,
	&act_kind_shifting,
};

const size_t act_kind_count = sizeof(act_kind_table) / sizeof(act_kind_table[0]);

const struct act_kind *act_kind_for_device_type(uint8_t device_type)
{
	for (size_t i = 0u; i < act_kind_count; i++) {
		if (act_kind_table[i]->device_type == device_type) {
			return act_kind_table[i];
		}
	}
	return NULL;
}

const struct act_kind *act_kind_by_name(const char *name, size_t len)
{
	for (size_t i = 0u; i < act_kind_count; i++) {
		if (act_word_is(name, len, act_kind_table[i]->name)) {
			return act_kind_table[i];
		}
	}
	return NULL;
}

uint8_t act_kind_page_values(const struct act_kind *k, const uint8_t page[8],
			     const uint8_t *age_page, uint32_t since_ms,
			     struct act_value *out, uint8_t cap)
{
	uint8_t n = k->values(page, out, cap);
	uint8_t kept = 0u;

	if (page[0] != 1u || k->main_fresh == NULL ||
	    k->main_fresh(page, age_page, since_ms)) {
		return n;
	}
	for (uint8_t i = 0u; i < n; i++) {
		if (out[i].field_id != ACT_FIELD_MAIN) {
			out[kept++] = out[i];
		}
	}
	return kept;
}

void act_pages_reset(struct act_pages *c)
{
	memset(c, 0, sizeof(*c));
}

void act_repeat_burst(struct act_repeat *r, uint8_t seq, const uint8_t pkt[8])
{
	if (seq != 0u) {
		memcpy(r->pkt, pkt, sizeof(r->pkt));
		r->have = true;
	}
}

bool act_repeat_drop(struct act_repeat *r, const uint8_t page[8])
{
	bool drop = r->have && memcmp(r->pkt, page, sizeof(r->pkt)) == 0;

	if (!drop) {
		r->have = false;
	}
	return drop;
}

bool act_pages_heard(struct act_pages *c, const uint8_t body[8], uint32_t now,
		     uint32_t repost_ms)
{
	uint8_t i = body[0] - 1u;
	bool fresh;

	if (body[0] != 1u && body[0] != 2u) {
		return false;
	}
	fresh = !c->have[i] || memcmp(c->page[i], body, 8) != 0 ||
		(uint32_t)(now - c->posted[i]) >= repost_ms;
	if (fresh) {
		memcpy(c->page[i], body, 8);
		c->have[i] = true;
		c->posted[i] = now;
	}
	c->heard[i] = now;
	return fresh;
}

bool act_pages_joined(const struct act_kind *k, const struct act_pages *c, uint32_t now)
{
	return k->main_fresh != NULL && c->have[0] && c->have[1] &&
	       (uint32_t)(now - c->heard[0]) <= k->main_fresh_ms &&
	       k->main_fresh(c->page[0], c->page[1], 0u);
}

uint32_t act_keepalive_ms(uint16_t period)
{
	/* window ms = period * ACT_STALE_PERIODS * 1000 / 32768 */
	uint32_t share = ((uint32_t)period * ACT_STALE_PERIODS * 1000u) /
			 (32768u * ACT_KEEPALIVE_SHARE);

	if (period == 0u || share >= ACT_KEEPALIVE_MS) {
		return ACT_KEEPALIVE_MS;
	}
	return share != 0u ? share : 1u;
}

bool act_presence_heard(struct act_presence *p, uint32_t now, uint32_t interval_ms)
{
	bool due = !p->avail || (uint32_t)(now - p->beat) >= interval_ms;

	p->heard = now;
	p->avail = true;
	if (due) {
		p->beat = now;
	}
	return due;
}

bool act_presence_silent(struct act_presence *p, uint32_t now, uint32_t silent_ms)
{
	if (!p->avail || (uint32_t)(now - p->heard) <= silent_ms) {
		return false;
	}
	p->avail = false;
	return true;
}

/* ── Parsing ────────────────────────────────────────────────────────────── */

bool act_word_is(const char *p, size_t len, const char *w)
{
	size_t n = strlen(w);

	return len == n && memcmp(p, w, n) == 0;
}

int act_parse_int(const char *p, size_t len, int32_t lo, int32_t hi, int32_t *out)
{
	bool neg = false;
	int64_t v = 0;
	size_t i = 0u;

	if (p == NULL || len == 0u || len > 11u) {
		return -EINVAL;
	}
	if (p[0] == '-') {
		neg = true;
		i = 1u;
		if (len == 1u) {
			return -EINVAL;
		}
	}
	for (; i < len; i++) {
		if (p[i] < '0' || p[i] > '9') {
			return -EINVAL;
		}
		v = v * 10 + (p[i] - '0');
	}
	if (neg) {
		v = -v;
	}
	if (v < lo || v > hi) {
		return -EINVAL;
	}
	*out = (int32_t)v;
	return 0;
}

bool act_token(const char **p, size_t *len, const char **tok, size_t *tlen)
{
	const char *s = *p;
	size_t n = *len;
	size_t k = 0u;

	while (n > 0u && *s == ' ') {
		s++;
		n--;
	}
	if (n == 0u) {
		*p = s;
		*len = 0u;
		return false;
	}
	while (k < n && s[k] != ' ') {
		k++;
	}
	*tok = s;
	*tlen = k;
	*p = s + k;
	*len = n - k;
	return true;
}

/* A decimal as Python's int() takes it: an optional sign, digits. */
static int parse_i64(const char *p, size_t len, int64_t *out)
{
	bool neg = false;
	uint64_t v = 0u;
	size_t i = 0u;

	if (len > 0u && (p[0] == '-' || p[0] == '+')) {
		neg = p[0] == '-';
		i = 1u;
	}
	if (i == len || len - i > 15u) {
		return -EINVAL;
	}
	for (; i < len; i++) {
		if (p[i] < '0' || p[i] > '9') {
			return -EINVAL;
		}
		v = v * 10u + (uint64_t)(p[i] - '0');
	}
	*out = neg ? -(int64_t)v : (int64_t)v;
	return 0;
}

/* "<key><decimal>" in [0, hi]: 1 it is one, 0 not this key, -EINVAL bad. */
static int keyed(const char *tok, size_t tl, const char *key, int64_t hi, int64_t *v)
{
	size_t kl = strlen(key);

	if (tl < kl || memcmp(tok, key, kl) != 0) {
		return 0;
	}
	if (parse_i64(tok + kl, tl - kl, v) != 0 || *v < 0 || *v > hi) {
		return -EINVAL;
	}
	return 1;
}

/* `v` little-endian in `w` bytes, if it fits. A negative value is two's
 * complement, as Python's le() writes it, signed parameter or not. */
static bool put_le(uint8_t *b, uint8_t w, bool sgn, int64_t v)
{
	int64_t lo = -((int64_t)1 << (8u * w - 1u));
	int64_t hi = sgn ? ((int64_t)1 << (8u * w - 1u)) - 1 : ((int64_t)1 << (8u * w)) - 1;

	if (v < lo || v > hi) {
		return false;
	}
	for (uint8_t i = 0u; i < w; i++) {
		b[i] = (uint8_t)((uint64_t)v >> (8u * i));
	}
	return true;
}

/* The common commands (actuator 15.1). request_control and add_controller
 * are the link's; query, get_parameter and set_parameter are special. */
#define R  (ACT_P_REASON | ACT_P_OPTIONAL | 1u)
#define Q  (ACT_P_SEQ | 1u)
#define O1 (ACT_P_OPTIONAL | 1u)
static const struct act_op common_ops[] = {
	{ "release_control", 0x01u, 0u, 0, { 0 } },
	{ "describe", 0x02u, 0u, 7, { 1u, 1u, 1u, 1u, 1u, 1u, 1u } },
	{ "keep_alive", 0x04u, 0u, 1, { 2u } },
	{ "stop", 0x05u, 0u, 1, { R } },
	{ "cancel", 0x06u, 0u, 1, { R } },
	{ "set_mode", 0x07u, 0u, 2, { 1u, R } },
	{ "input", 0x08u, 0u, 6, { Q, 1u, 1u, 1u, 1u, 1u } },
	{ "apply_preset", 0x09u, 0u, 2, { 1u, R } },
	{ "restore_previous", 0x0Au, 0u, 1, { R } },
	{ "lock", 0x0Bu, 0u, 1, { R } },
	{ "unlock", 0x0Cu, 0u, 0, { 0 } },
	{ "clear_fault", 0x0Du, 0u, 0, { 0 } },
	{ "calibrate", 0x0Eu, 0u, 1, { 1u } },
	{ "reset_counters", 0x0Fu, 0u, 1, { 1u } },
	{ "get_descriptor", 0x20u, 0u, 3, { 1u, O1, O1 } },
	{ "remove_controller", 0x24u, 0u, 1, { 1u } },
	{ "set_role", 0x25u, 0u, 2, { 1u, 1u } },
	{ "open_window", 0x26u, 0u, 1, { 1u } },
	{ "teach", 0x27u, 0u, 3, { 1u, O1, O1 } },
	{ "move_to", 0x28u, 0u, 2, { 1u, R } },
	{ "set_position", 0x29u, 0u, 2, { 1u, R } },
	{ "step", 0x2Au, 0u, 3, { Q, ACT_P_SIGNED | 1u, R } },
	{ "toggle", 0x2Bu, 0u, 2, { Q, R } },
	{ "hold", 0x2Cu, 0u, 1, { R } },
};
#undef R
#undef Q
#undef O1

/* The common parameters' value lengths, ids 1-10 (actuator 19.3). */
static const uint8_t common_param_w[] = { 2u, 2u, 1u, 1u, 2u, 2u, 2u, 1u, 5u, 4u };

static const struct act_op *find_op(const struct act_kind *k, const char *w, size_t wl)
{
	if (k != NULL && k->ops != NULL) {
		size_t pl = k->prefix != NULL ? strlen(k->prefix) : 0u;
		bool prefixed = pl != 0u && wl > pl + 1u && memcmp(w, k->prefix, pl) == 0 &&
				w[pl] == '_';

		for (uint8_t i = 0u; i < k->nops; i++) {
			const struct act_op *o = &k->ops[i];

			if ((prefixed && act_word_is(w + pl + 1u, wl - pl - 1u, o->name)) ||
			    ((o->flags & ACT_OP_PREFIXED) == 0u && act_word_is(w, wl, o->name))) {
				return o;
			}
		}
	}
	for (size_t i = 0u; i < sizeof(common_ops) / sizeof(common_ops[0]); i++) {
		if (act_word_is(w, wl, common_ops[i].name)) {
			return &common_ops[i];
		}
	}
	return NULL;
}

static uint8_t param_width(const struct act_kind *k, int64_t pid)
{
	if (pid >= 1 && pid <= 10) {
		return common_param_w[pid - 1];
	}
	if (k != NULL && k->param_w != NULL && pid >= 16 && pid - 16 < k->nparam_w) {
		return k->param_w[pid - 16];
	}
	return 0u;
}

static bool byte_ok(int64_t v)
{
	return v >= 0 && v <= 0xFF;
}

/* query <page> [<d1> [<d2>]]: page 70 bytes 1-7, a data page request with
 * serial 0xFFFF, sent once, unacknowledged
 * (tools/ant_component_control.py query_hex()). */
static int query_body(const int64_t *a, uint8_t na, uint8_t *body)
{
	if (na < 1u || na > 3u || !byte_ok(a[0]) || (na >= 2u && !byte_ok(a[1])) ||
	    (na == 3u && !byte_ok(a[2]))) {
		return -EINVAL;
	}
	body[0] = RADIANT_ACT_OP_QUERY;
	body[1] = 0xFFu;
	body[2] = 0xFFu;
	body[3] = na >= 2u ? (uint8_t)a[1] : 0xFFu;
	body[4] = na == 3u ? (uint8_t)a[2] : 0xFFu;
	body[5] = 1u;
	body[6] = (uint8_t)a[0];
	body[7] = 1u;
	return 8;
}

/* get_parameter <id> [<index>]; set_parameter <id> <value>. */
static int parameter_body(const struct act_kind *k, bool set, const int64_t *a, uint8_t na,
			  uint8_t *body)
{
	uint8_t pw;

	if (na < 1u || a[0] < 1 || !byte_ok(a[0])) {
		return -EINVAL;
	}
	body[1] = (uint8_t)a[0];
	if (!set) {
		body[0] = RADIANT_ACT_OP_GET_PARAMETER;
		if (na == 1u) {
			return 2;
		}
		if (na != 2u || !byte_ok(a[1])) {
			return -EINVAL;
		}
		body[2] = (uint8_t)a[1];
		return 3;
	}
	body[0] = RADIANT_ACT_OP_SET_PARAMETER;
	pw = param_width(k, a[0]);
	if (na != 2u || pw == 0u || 2u + pw > RADIANT_ACT_BODY_MAX ||
	    !put_le(&body[2], pw, false, a[1])) {
		return -EINVAL;
	}
	return 2 + pw;
}

/* An ordinary command: its parameters in order. */
static int op_body(const struct act_op *o, const int64_t *a, uint8_t na, bool have_reason,
		   int64_t given_reason, uint8_t dflt_reason, uint8_t seq, uint8_t *body)
{
	uint8_t n = 1u;
	uint8_t ai = 0u;
	uint8_t nargs = 0u;

	for (uint8_t i = 0u; i < o->np; i++) {
		nargs += (o->p[i] & ACT_P_SEQ) == 0u ? 1u : 0u;
	}
	if (na > nargs) {
		return -EINVAL;
	}
	body[0] = o->op;
	for (uint8_t i = 0u; i < o->np; i++) {
		uint8_t f = o->p[i];
		uint8_t pw = f & ACT_P_WIDTH;
		int64_t v;

		if ((f & ACT_P_SEQ) != 0u) {
			v = seq;
		} else if ((f & ACT_P_REASON) != 0u && have_reason) {
			v = given_reason;
		} else if (ai < na) {
			v = a[ai++];
		} else if ((f & ACT_P_REASON) != 0u && dflt_reason != 0xFFu) {
			v = dflt_reason;
		} else if ((f & ACT_P_OPTIONAL) != 0u) {
			break; /* left out, and everything after it */
		} else {
			return -EINVAL; /* a parameter missing */
		}
		if (n + pw > RADIANT_ACT_BODY_MAX ||
		    !put_le(&body[n], pw, (f & ACT_P_SIGNED) != 0u, v)) {
			return -EINVAL;
		}
		n += pw;
	}
	return ai == na ? (int)n : -EINVAL;
}

#define ARGS_MAX 8u

int act_kind_command(const struct act_kind *k, const char *p, size_t len, uint8_t reason,
		     uint8_t seq, uint8_t body[RADIANT_ACT_BODY_MAX], char name[ACT_NAME_MAX],
		     int32_t *id)
{
	const char *w;
	size_t wl;
	const char *tok;
	size_t tl;
	int64_t args[ARGS_MAX];
	uint8_t na = 0u;
	int64_t v;
	bool have_reason = false;
	int64_t given_reason = 0;
	const struct act_op *o;

	if (id != NULL) {
		*id = -1;
	}
	if (name != NULL) {
		name[0] = '\0';
	}
	if (p == NULL || body == NULL) {
		return -EINVAL;
	}
	while (len > 0u && (p[len - 1u] == ' ' || p[len - 1u] == '\r' || p[len - 1u] == '\n')) {
		len--;
	}
	if (!act_token(&p, &len, &w, &wl)) {
		return -EINVAL;
	}
	if (name != NULL) {
		size_t c = wl < ACT_NAME_MAX - 1u ? wl : ACT_NAME_MAX - 1u;

		memcpy(name, w, c);
		name[c] = '\0';
	}
	/* id= first: a refusal still carries it */
	{
		const char *q = p;
		size_t ql = len;

		while (act_token(&q, &ql, &tok, &tl)) {
			if (keyed(tok, tl, "id=", 0xFFFF, &v) > 0 && id != NULL) {
				*id = (int32_t)v;
			}
		}
	}
	while (act_token(&p, &len, &tok, &tl)) {
		int r = keyed(tok, tl, "reason=", 0xFF, &v);

		if (r > 0) {
			have_reason = true;
			given_reason = v;
			continue;
		}
		if (r == 0) {
			r = keyed(tok, tl, "id=", 0xFFFF, &v);
			if (r > 0) {
				continue;
			}
		}
		if (r < 0 || na == ARGS_MAX || parse_i64(tok, tl, &args[na]) != 0) {
			return -EINVAL;
		}
		na++;
	}
	memset(body, 0xFF, RADIANT_ACT_BODY_MAX);
	if (act_word_is(w, wl, "query")) {
		return query_body(args, na, body);
	}
	if (act_word_is(w, wl, "get_parameter") || act_word_is(w, wl, "set_parameter")) {
		return parameter_body(k, w[0] == 's', args, na, body);
	}
	o = find_op(k, w, wl);
	if (o == NULL) {
		return -EINVAL;
	}
	return op_body(o, args, na, have_reason, given_reason, reason, seq, body);
}

int act_kind_page1_json(const struct act_kind *k, const uint8_t page[8], char *out, size_t cap)
{
	struct act_json j;

	act_json_init(&j, out, cap);
	for (uint8_t i = 0u; k != NULL && i < k->npage1; i++) {
		const struct act_field *f = &k->page1[i];
		uint8_t nb = (uint8_t)((f->bit + f->width + 7u) / 8u);
		uint64_t word = 0u;
		int64_t val;

		for (uint8_t b = 0u; b < nb && f->byte + b < 8u; b++) {
			word |= (uint64_t)page[f->byte + b] << (8u * b);
		}
		word = (word >> f->bit) & ((1ull << f->width) - 1u);
		val = (int64_t)word;
		if (f->sgn && (word >> (f->width - 1u)) != 0u) {
			val -= (int64_t)1 << f->width;
		}
		act_json_int(&j, f->name, val);
	}
	return act_json_end(&j);
}

/* ── Names ──────────────────────────────────────────────────────────────── */

const char *act_state_name(uint8_t state)
{
	static const char *const names[] = {
		"accepted", "pending", "executing", "completed", "cancelled",
		"superseded", "expired", "blocked", "rejected", "failed",
		"partial",
	};

	if (state < sizeof(names) / sizeof(names[0])) {
		return names[state];
	}
	return state == RADIANT_ACT_STATE_NONE ? "none" : "reserved";
}

const char *act_reason_name(uint8_t reason)
{
	static const char *const names[] = {
		"none", "stale_session", "not_permitted", "out_of_range", "mode",
		"overridden", "battery", "fault", "timeout", "member_missing",
		"restart", "not_supported", "direction_not_supported", "not_configured",
		"measurement_stale", "reservoir_empty", "leak", "sensor", "too_hot",
		"waiting_for_wheel_speed", "waiting_for_member", "at_limit",
		"protection", "position_unknown", "busy", "reversed", "locked",
		"not_stationary", "controllers_full", "invalid_parameter",
		"configuration_held", "waiting_for_condition",
	};

	if (reason < sizeof(names) / sizeof(names[0])) {
		return names[reason];
	}
	return reason == 0xFFu ? "unknown" : NULL;
}

const char *act_basis_name(uint8_t basis)
{
	static const char *const names[] = { "measured", "estimated", "assumed", "already_there" };

	return basis < 4u ? names[basis] : "unknown";
}

const char *act_validity_name(uint8_t validity)
{
	static const char *const names[] = { "valid", "provisional", "stale", "invalid" };

	return names[validity & 3u];
}

/* ── Records ────────────────────────────────────────────────────────────── */

bool act_record_value(const struct radiant_act_record *r, struct act_value *out)
{
	int64_t v;

	if (r == NULL || out == NULL || r->quantity == 0u || r->quantity > 15u ||
	    r->validity > 1u) {
		return false;
	}
	out->field_id = (uint8_t)(ACT_FIELD_RECORD_0 + r->quantity);
	switch (r->quantity) {
	case 1:  /* wheel speed, 0.01 m/s */
	case 5:  /* apparent wind speed */
		out->field_type = RADIANT_FIELD_SPEED;
		out->exp = -2;
		v = r->value;
		break;
	case 2:  /* brake applied */
		out->field_type = RADIANT_FIELD_BOOLEAN_STATE;
		out->exp = 0;
		v = r->value != 0u ? 1 : 0;
		break;
	case 6:  /* gradient, sint16 0.01 % */
		out->field_type = RADIANT_FIELD_PERCENTAGE;
		out->exp = -2;
		v = (int16_t)r->value;
		break;
	case 7:  /* air temperature, sint16 0.01 degC, in K */
		out->field_type = RADIANT_FIELD_TEMPERATURE;
		out->exp = -2;
		v = (int64_t)(int16_t)r->value + 27315;
		break;
	case 8:  /* lever position, 0.01 % */
		out->field_type = RADIANT_FIELD_PERCENTAGE;
		out->exp = -2;
		v = r->value;
		break;
	case 9:  /* line pressure, 0.01 bar = 1000 Pa */
		out->field_type = RADIANT_FIELD_PRESSURE;
		out->exp = 3;
		v = r->value;
		break;
	case 10: /* brake force, sint16 1 N */
		out->field_type = RADIANT_FIELD_FORCE;
		out->exp = 0;
		v = (int16_t)r->value;
		break;
	case 11: /* brake torque, sint16 0.1 N.m */
		out->field_type = RADIANT_FIELD_TORQUE;
		out->exp = -1;
		v = (int16_t)r->value;
		break;
	case 12: /* deceleration, sint16 0.01 m/s^2 */
		out->field_type = RADIANT_FIELD_ACCELERATION;
		out->exp = -2;
		v = (int16_t)r->value;
		break;
	case 13: /* rotor temperature, sint16 0.1 degC, in K at 0.01 */
		out->field_type = RADIANT_FIELD_TEMPERATURE;
		out->exp = -2;
		v = (int64_t)(int16_t)r->value * 10 + 27315;
		break;
	case 14: /* pad remaining, 0.01 mm */
		out->field_type = RADIANT_FIELD_LENGTH;
		out->exp = -5;
		v = r->value;
		break;
	case 15: /* ambient pressure, 1 hPa */
		out->field_type = RADIANT_FIELD_PRESSURE;
		out->exp = 2;
		v = r->value;
		break;
	default: /* 3 lean, 4 yaw: angles in 0.1 deg and 0.001 rad (MQTT only) */
		return false;
	}
	out->raw = v;
	return true;
}

/* ── JSON ───────────────────────────────────────────────────────────────── */

void act_json_init(struct act_json *j, char *buf, size_t cap)
{
	j->buf = buf;
	j->cap = cap;
	j->len = 0u;
	j->overflow = cap == 0u;
	if (cap != 0u) {
		buf[0] = '\0';
	}
}

void act_json_raw(struct act_json *j, const char *s)
{
	size_t n = strlen(s);

	if (j->overflow || j->len + n + 1u > j->cap) {
		j->overflow = true;
		return;
	}
	memcpy(&j->buf[j->len], s, n + 1u);
	j->len += n;
}

void act_json_int(struct act_json *j, const char *key, int64_t v)
{
	char tmp[48];

	(void)snprintf(tmp, sizeof(tmp), "\"%s\":%ld,", key, (long)v);
	act_json_raw(j, tmp);
}

void act_json_uint(struct act_json *j, const char *key, uint32_t v)
{
	char tmp[48];

	(void)snprintf(tmp, sizeof(tmp), "\"%s\":%lu,", key, (unsigned long)v);
	act_json_raw(j, tmp);
}

void act_json_str(struct act_json *j, const char *key, const char *v)
{
	char tmp[64];

	(void)snprintf(tmp, sizeof(tmp), "\"%s\":\"%s\",", key, v);
	act_json_raw(j, tmp);
}

void act_json_bool(struct act_json *j, const char *key, bool v)
{
	char tmp[40];

	(void)snprintf(tmp, sizeof(tmp), "\"%s\":%s,", key, v ? "true" : "false");
	act_json_raw(j, tmp);
}

int act_json_end(struct act_json *j)
{
	if (j->overflow) {
		return -1;
	}
	if (j->len > 0u && j->buf[j->len - 1u] == ',') {
		j->len--;
		j->buf[j->len] = '\0';
	}
	return (int)j->len;
}
