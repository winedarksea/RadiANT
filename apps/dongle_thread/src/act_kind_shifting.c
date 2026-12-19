/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind_shifting.c - the gear changer (kind 7, device type 0x67) as the
 * dongle sees it: pages 1 and 2 (docs/radiant-shifting.md) and the words
 * "shift <n>" (SHIFT, + harder, - easier), "gear <g>" (SET_GEAR),
 * "front_toggle" (TOGGLE), "recover" (RECOVER) and "trim <n>" (TRIM). See
 * act_kind.h. Records ride on page 3, the standby grid's 8190 as the
 * dropper's.
 *
 * Provenance: this project's own specification; the codec is
 * radiant_act_shifting.h's.
 */
#include <errno.h>

#include <radiant/radiant_act_shifting.h>
#include <radiant/radiant_bridge.h>

#include "act_kind.h"

static int state_json(const uint8_t page[8], char *out, size_t cap)
{
	struct act_json j;

	act_json_init(&j, out, cap);
	if (page[0] == RADIANT_ACT_PAGE_STATE) {
		struct radiant_act_shifting_p1 p;

		if (radiant_act_shifting_p1_decode(page, &p) != 0) {
			return 0;
		}
		act_json_int(&j, "gear", p.gear);
		if (p.request_present) {
			act_json_int(&j, "requested", p.requested_gear);
		}
		act_json_int(&j, "gear_count", p.gear_count);
		act_json_int(&j, "mode", p.mode);
		act_json_bool(&j, "moving", p.moving);
		act_json_bool(&j, "override", p.rider_override);
		act_json_bool(&j, "hold", p.hold_active);
		act_json_bool(&j, "fault", p.fault);
		act_json_str(&j, "basis", act_basis_name(p.basis));
		act_json_str(&j, "last_state", act_state_name(p.last_procedure));
		return act_json_end(&j);
	}
	if (page[0] == 2u) {
		struct radiant_act_shifting_p2 p;

		if (radiant_act_shifting_p2_decode(page, &p) != 0) {
			return 0;
		}
		if (p.trim != (int8_t)0x82) {
			act_json_int(&j, "trim", p.trim);
		}
		act_json_int(&j, "refused_easier", p.refused_easier);
		act_json_int(&j, "refused_harder", p.refused_harder);
		act_json_int(&j, "failed", p.failed);
		act_json_bool(&j, "automatic_seen", p.automatic_seen);
		return act_json_end(&j);
	}
	return 0;
}

static uint8_t values(const uint8_t page[8], struct act_value *out, uint8_t cap)
{
	struct radiant_act_shifting_p1 p;
	uint8_t n = 0u;

	if (page[0] != RADIANT_ACT_PAGE_STATE || radiant_act_shifting_p1_decode(page, &p) != 0) {
		return 0u;
	}
	/* 0xFE: position lost (shifting 3.9); not posted as a gear */
	if (p.gear < 0xFEu) {
		act_value_put(out, &n, cap, ACT_FIELD_MAIN, RADIANT_FIELD_ENUM_GENERIC, 0, p.gear);
	}
	if (p.request_present) {
		act_value_put(out, &n, cap, ACT_FIELD_REQUESTED, RADIANT_FIELD_ENUM_GENERIC, 0,
			      p.requested_gear);
	}
	act_value_put(out, &n, cap, ACT_FIELD_MODE, RADIANT_FIELD_ENUM_GENERIC, 0, p.mode);
	act_value_put(out, &n, cap, ACT_FIELD_MOVING, RADIANT_FIELD_BOOLEAN_STATE, 0, p.moving);
	act_value_put(out, &n, cap, ACT_FIELD_FAULT, RADIANT_FIELD_BOOLEAN_STATE, 0, p.fault);
	act_value_put(out, &n, cap, ACT_FIELD_LAST_STATE, RADIANT_FIELD_ENUM_GENERIC, 0,
		      p.last_procedure);
	act_value_put(out, &n, cap, ACT_FIELD_OVERRIDE, RADIANT_FIELD_BOOLEAN_STATE, 0,
		      p.rider_override);
	act_value_put(out, &n, cap, ACT_FIELD_KIND_0, RADIANT_FIELD_ENUM_GENERIC, 0,
		      p.gear_count);
	return n;
}

static int signed_arg(const char *a, size_t al, int32_t lo, int32_t hi, int32_t *v)
{
	const char *tok;
	size_t tl;

	if (!act_token(&a, &al, &tok, &tl)) {
		return -EINVAL;
	}
	if (tl > 1u && tok[0] == '+') {
		tok++;
		tl--;
	}
	if (tl > 1u && tok[0] == '-') {
		if (act_parse_int(tok + 1, tl - 1u, 0, -lo, v) != 0) {
			return -EINVAL;
		}
		*v = -*v;
	} else if (act_parse_int(tok, tl, 0, hi, v) != 0) {
		return -EINVAL;
	}
	return act_token(&a, &al, &tok, &tl) ? -EINVAL : 0;
}

static int command(const char *w, size_t wl, const char *a, size_t al, uint8_t reason,
		   uint8_t seq, uint8_t body[RADIANT_ACT_BODY_MAX])
{
	const char *tok;
	size_t tl;
	int32_t v;

	if (act_word_is(w, wl, "shift")) {
		if (signed_arg(a, al, -127, 127, &v) != 0 || v == 0) {
			return -EINVAL;
		}
		return (int)radiant_act_shifting_shift_body(seq, (int8_t)v, reason, body);
	}
	if (act_word_is(w, wl, "trim")) {
		if (signed_arg(a, al, -127, 127, &v) != 0) {
			return -EINVAL;
		}
		return (int)radiant_act_shifting_trim_body(seq, (int8_t)v, reason, body);
	}
	if (act_word_is(w, wl, "gear")) {
		if (!act_token(&a, &al, &tok, &tl) || act_parse_int(tok, tl, 1, 253, &v) != 0 ||
		    act_token(&a, &al, &tok, &tl)) {
			return -EINVAL;
		}
		return (int)radiant_act_shifting_set_gear_body((uint8_t)v, reason, body);
	}
	if (act_word_is(w, wl, "front_toggle")) {
		if (act_token(&a, &al, &tok, &tl)) {
			return -EINVAL;
		}
		return (int)radiant_act_shifting_toggle_body(seq, reason, body);
	}
	if (act_word_is(w, wl, "recover")) {
		if (act_token(&a, &al, &tok, &tl)) {
			return -EINVAL;
		}
		body[0] = RADIANT_ACT_SHIFTING_OP_RECOVER;
		body[1] = reason;
		return 2;
	}
	return -ENOENT;
}

const struct act_kind act_kind_shifting = {
	.name = "gear_changer",
	.kind = RADIANT_ACT_KIND_GEAR_CHANGER,
	.device_type = RADIANT_ACT_SHIFTING_DEVICE_TYPE,
	.period = RADIANT_ACT_PERIOD_STANDBY,
	.record_page = 3u,
	.state_json = state_json,
	.values = values,
	.command = command,
};
