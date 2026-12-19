/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind_strength.c - a strength device (kind 6, device type 0x66) as
 * the dongle sees it: page 1 (docs/radiant-strength.md 4.2; no mode and no
 * last procedure there) and the configuration words of 4.7. See
 * act_kind.h.
 *
 * Provenance: this project's own specification; the opcodes are
 * radiant_act_strength.h's.
 */
#include <errno.h>

#include <radiant/radiant_act_strength.h>
#include <radiant/radiant_bridge.h>

#include "act_kind.h"

#define F_SET_IN_PROGRESS 0x01u
#define F_LOAD_ENGAGED    0x02u
#define F_FAULT           0x04u
#define F_CALIBRATING     0x08u
#define F_NOT_COUNTED     0x10u
#define F_ATTEMPT_SEEN    0x20u
#define F_SET_SEEN        0x40u

static const char *phase_name(uint8_t phase)
{
	static const char *const names[] = { "idle", "eccentric", "bottom_pause", "concentric",
					     "top_pause", "resting", "holding" };

	return phase < 7u ? names[phase] : (phase == 15u ? "unknown" : "other");
}

static int state_json(const uint8_t page[8], char *out, size_t cap)
{
	struct act_json j;
	uint8_t flags = page[5];

	if (page[0] != RADIANT_ACT_PAGE_STATE) {
		return 0;
	}
	act_json_init(&j, out, cap);
	act_json_str(&j, "phase", phase_name((uint8_t)(page[1] >> 4)));
	act_json_int(&j, "reps", page[4]);
	act_json_bool(&j, "set_in_progress", (flags & F_SET_IN_PROGRESS) != 0u);
	if ((flags & F_SET_SEEN) != 0u) {
		act_json_int(&j, "set_id_lo", page[3]);
	}
	if ((flags & F_ATTEMPT_SEEN) != 0u) {
		act_json_int(&j, "attempt_id_lo", page[2]);
		act_json_bool(&j, "last_not_counted", (flags & F_NOT_COUNTED) != 0u);
	}
	if (page[6] <= 100u) {
		act_json_int(&j, "velocity_loss", page[6]);
	}
	act_json_bool(&j, "load_engaged", (flags & F_LOAD_ENGAGED) != 0u);
	act_json_bool(&j, "calibrating", (flags & F_CALIBRATING) != 0u);
	act_json_bool(&j, "fault", (flags & F_FAULT) != 0u);
	return act_json_end(&j);
}

static uint8_t values(const uint8_t page[8], struct act_value *out, uint8_t cap)
{
	uint8_t n = 0u;

	if (page[0] != RADIANT_ACT_PAGE_STATE) {
		return 0u;
	}
	/* Reps of the current set: a count that restarts with each set, so an
	 * enum value, not an accumulating event count. */
	act_value_put(out, &n, cap, ACT_FIELD_MAIN, RADIANT_FIELD_ENUM_GENERIC, 0, page[4]);
	act_value_put(out, &n, cap, ACT_FIELD_FAULT, RADIANT_FIELD_BOOLEAN_STATE, 0,
		      (page[5] & F_FAULT) != 0u);
	act_value_put(out, &n, cap, ACT_FIELD_KIND_0, RADIANT_FIELD_ENUM_GENERIC, 0, page[1] >> 4);
	act_value_put(out, &n, cap, ACT_FIELD_KIND_0 + 1u, RADIANT_FIELD_BOOLEAN_STATE, 0,
		      (page[5] & F_SET_IN_PROGRESS) != 0u);
	if (page[6] <= 100u) {
		act_value_put(out, &n, cap, ACT_FIELD_KIND_0 + 2u, RADIANT_FIELD_PERCENTAGE, 0,
			      page[6]);
	}
	return n;
}

static int u16_arg(const char **a, size_t *al, int32_t hi, uint8_t *out)
{
	const char *tok;
	size_t tl;
	int32_t v;

	if (!act_token(a, al, &tok, &tl) || act_parse_int(tok, tl, 0, hi, &v) != 0) {
		return -EINVAL;
	}
	out[0] = (uint8_t)v;
	out[1] = (uint8_t)(v >> 8);
	return 0;
}

/* "start_set [target reps]", "end_set", "exercise <category> <subtype>",
 * "set_type <flags>", "tare". */
static int command(const char *w, size_t wl, const char *a, size_t al, uint8_t reason,
		   uint8_t seq, uint8_t body[RADIANT_ACT_BODY_MAX])
{
	const char *tok;
	size_t tl;
	int32_t v = 0;

	(void)reason;
	(void)seq;
	if (act_word_is(w, wl, "start_set")) {
		if (act_token(&a, &al, &tok, &tl) &&
		    (act_parse_int(tok, tl, 0, 252, &v) != 0 || act_token(&a, &al, &tok, &tl))) {
			return -EINVAL;
		}
		body[0] = RADIANT_STRENGTH_OP_START_SET;
		body[1] = (uint8_t)v;
		return 2;
	}
	if (act_word_is(w, wl, "end_set") || act_word_is(w, wl, "tare")) {
		if (act_token(&a, &al, &tok, &tl)) {
			return -EINVAL;
		}
		body[0] = act_word_is(w, wl, "tare") ? RADIANT_STRENGTH_OP_TARE
						     : RADIANT_STRENGTH_OP_END_SET;
		return 1;
	}
	if (act_word_is(w, wl, "exercise")) {
		body[0] = RADIANT_STRENGTH_OP_SET_EXERCISE;
		if (u16_arg(&a, &al, 0xFFFF, &body[1]) != 0 ||
		    u16_arg(&a, &al, 0xFFFF, &body[3]) != 0 || act_token(&a, &al, &tok, &tl)) {
			return -EINVAL;
		}
		return 5;
	}
	if (act_word_is(w, wl, "set_type")) {
		if (!act_token(&a, &al, &tok, &tl) || act_parse_int(tok, tl, 0, 31, &v) != 0 ||
		    act_token(&a, &al, &tok, &tl)) {
			return -EINVAL;
		}
		body[0] = RADIANT_STRENGTH_OP_SET_TYPE;
		body[1] = (uint8_t)v;
		return 2;
	}
	return -ENOENT;
}

const struct act_kind act_kind_strength = {
	.name = "strength",
	.kind = RADIANT_ACT_KIND_STRENGTH,
	.device_type = 0x66u,
	.period = 4096u,
	.record_page = 8u,
	.state_json = state_json,
	.values = values,
	.command = command,
};
