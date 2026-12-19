/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind.c - the kind table, the common command words, the names of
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

static int hex_nibble(char c)
{
	if (c >= '0' && c <= '9') {
		return c - '0';
	}
	if (c >= 'a' && c <= 'f') {
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F') {
		return c - 'A' + 10;
	}
	return -1;
}

/* The word's single argument as an integer in [lo, hi]. */
static int one_arg(const char *args, size_t alen, int32_t lo, int32_t hi, int32_t *v)
{
	const char *tok;
	size_t tlen;

	if (!act_token(&args, &alen, &tok, &tlen) || act_token(&args, &alen, &tok, &tlen)) {
		/* none, or more than one */
		return -EINVAL;
	}
	return act_parse_int(tok, tlen, lo, hi, v);
}

static bool no_args(const char *args, size_t alen)
{
	const char *tok;
	size_t tlen;

	return !act_token(&args, &alen, &tok, &tlen);
}

static int common(const char *w, size_t wl, const char *a, size_t al, uint8_t reason,
		  uint8_t seq, uint8_t *b)
{
	static const struct {
		const char *word;
		uint8_t op;
		bool reason;
	} plain[] = {
		{ "stop", RADIANT_ACT_OP_STOP, true },
		{ "cancel", RADIANT_ACT_OP_CANCEL, true },
		{ "hold", RADIANT_ACT_OP_HOLD, true },
		{ "lock", RADIANT_ACT_OP_LOCK, true },
		{ "restore", RADIANT_ACT_OP_RESTORE_PREVIOUS, true },
		{ "unlock", RADIANT_ACT_OP_UNLOCK, false },
		{ "clear_fault", RADIANT_ACT_OP_CLEAR_FAULT, false },
		{ "release_control", RADIANT_ACT_OP_RELEASE_CONTROL, false },
	};
	int32_t v;

	for (size_t i = 0u; i < sizeof(plain) / sizeof(plain[0]); i++) {
		if (act_word_is(w, wl, plain[i].word)) {
			if (!no_args(a, al)) {
				return -EINVAL;
			}
			b[0] = plain[i].op;
			if (plain[i].reason) {
				b[1] = reason;
				return 2;
			}
			return 1;
		}
	}
	if (act_word_is(w, wl, "toggle")) {
		if (!no_args(a, al)) {
			return -EINVAL;
		}
		b[0] = RADIANT_ACT_OP_TOGGLE;
		b[1] = seq;
		b[2] = reason;
		return 3;
	}
	if (act_word_is(w, wl, "mode") || act_word_is(w, wl, "preset") ||
	    act_word_is(w, wl, "move") || act_word_is(w, wl, "position")) {
		static const struct {
			const char *word;
			uint8_t op;
			int32_t hi;
		} one[] = {
			{ "mode", RADIANT_ACT_OP_SET_MODE, 15 },
			{ "preset", RADIANT_ACT_OP_APPLY_PRESET, 14 },
			{ "move", RADIANT_ACT_OP_MOVE_TO, 100 },
			{ "position", RADIANT_ACT_OP_SET_POSITION, 255 },
		};

		for (size_t i = 0u; i < sizeof(one) / sizeof(one[0]); i++) {
			if (act_word_is(w, wl, one[i].word)) {
				if (one_arg(a, al, 0, one[i].hi, &v) != 0) {
					return -EINVAL;
				}
				b[0] = one[i].op;
				b[1] = (uint8_t)v;
				b[2] = reason;
				return 3;
			}
		}
	}
	if (act_word_is(w, wl, "step")) {
		if (one_arg(a, al, -128, 127, &v) != 0 || v == 0) {
			return -EINVAL;
		}
		b[0] = RADIANT_ACT_OP_STEP;
		b[1] = seq;
		b[2] = (uint8_t)(int8_t)v;
		b[3] = reason;
		return 4;
	}
	if (act_word_is(w, wl, "calibrate")) {
		v = 0;
		if (!no_args(a, al) && one_arg(a, al, 0, 255, &v) != 0) {
			return -EINVAL;
		}
		b[0] = RADIANT_ACT_OP_CALIBRATE;
		b[1] = (uint8_t)v;
		return 2;
	}
	if (act_word_is(w, wl, "raw")) {
		const char *tok;
		size_t tlen;

		if (!act_token(&a, &al, &tok, &tlen) || !no_args(a, al) || tlen < 2u ||
		    tlen > 2u * RADIANT_ACT_BODY_MAX || (tlen % 2u) != 0u) {
			return -EINVAL;
		}
		for (size_t i = 0u; i < tlen / 2u; i++) {
			int hi = hex_nibble(tok[2u * i]);
			int lo = hex_nibble(tok[2u * i + 1u]);

			if (hi < 0 || lo < 0) {
				return -EINVAL;
			}
			b[i] = (uint8_t)((hi << 4) | lo);
		}
		return (int)(tlen / 2u);
	}
	return -EINVAL;
}

int act_kind_command(const struct act_kind *k, const char *p, size_t len, uint8_t reason,
		     uint8_t seq, uint8_t body[RADIANT_ACT_BODY_MAX])
{
	const char *w;
	size_t wl;
	int rc;

	if (p == NULL || body == NULL) {
		return -EINVAL;
	}
	while (len > 0u && (p[len - 1u] == ' ' || p[len - 1u] == '\r' || p[len - 1u] == '\n')) {
		len--;
	}
	if (!act_token(&p, &len, &w, &wl)) {
		return -EINVAL;
	}
	memset(body, 0xFF, RADIANT_ACT_BODY_MAX);
	if (k != NULL && k->command != NULL) {
		rc = k->command(w, wl, p, len, reason, seq, body);
		if (rc != -ENOENT) {
			return rc;
		}
		memset(body, 0xFF, RADIANT_ACT_BODY_MAX);
	}
	return common(w, wl, p, len, reason, seq, body);
}

const char *act_kind_op_name(uint8_t opcode, char buf[8])
{
	switch (opcode) {
	case RADIANT_ACT_OP_REQUEST_CONTROL: return "request_control";
	case RADIANT_ACT_OP_RELEASE_CONTROL: return "release_control";
	case RADIANT_ACT_OP_STOP:            return "stop";
	case RADIANT_ACT_OP_CANCEL:          return "cancel";
	case RADIANT_ACT_OP_SET_MODE:        return "mode";
	case RADIANT_ACT_OP_APPLY_PRESET:    return "preset";
	case RADIANT_ACT_OP_RESTORE_PREVIOUS: return "restore";
	case RADIANT_ACT_OP_LOCK:            return "lock";
	case RADIANT_ACT_OP_UNLOCK:          return "unlock";
	case RADIANT_ACT_OP_CLEAR_FAULT:     return "clear_fault";
	case RADIANT_ACT_OP_CALIBRATE:       return "calibrate";
	case RADIANT_ACT_OP_MOVE_TO:         return "move";
	case RADIANT_ACT_OP_SET_POSITION:    return "position";
	case RADIANT_ACT_OP_STEP:            return "step";
	case RADIANT_ACT_OP_TOGGLE:          return "toggle";
	case RADIANT_ACT_OP_HOLD:            return "hold";
	case RADIANT_ACT_OP_SET_ROLE:        return "set_role";
	default:
		(void)snprintf(buf, 8, "op_%02x", opcode);
		return buf;
	}
}

/* ── Names ──────────────────────────────────────────────────────────────── */

const char *act_state_name(uint8_t state)
{
	static const char *const names[] = {
		"accepted", "pending", "executing", "completed", "cancelled",
		"superseded", "expired", "blocked", "rejected", "failed",
		"partially_completed",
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
