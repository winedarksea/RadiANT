/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind_fan.c - the fan (kind 8, device type 0x62) as the dongle sees it:
 * page 1 (docs/radiant-future-components.md 12.8) and the words "speed"
 * and "oscillation" (12.5). See act_kind.h.
 *
 * Provenance: this project's own specification; the codec is
 * radiant_act_fan.h's.
 */
#include <errno.h>

#include <radiant/radiant_act_fan.h>
#include <radiant/radiant_bridge.h>

#include "act_kind.h"

static int state_json(const uint8_t page[8], char *out, size_t cap)
{
	struct radiant_act_fan_page1 p;
	struct act_json j;

	if (page[0] != RADIANT_ACT_PAGE_STATE || radiant_act_fan_page1_decode(page, &p) != 0) {
		return 0;
	}
	act_json_init(&j, out, cap);
	act_json_int(&j, "speed", p.speed);
	if (p.request_present) {
		act_json_int(&j, "requested", p.requested);
	}
	act_json_int(&j, "mode", p.mode);
	act_json_bool(&j, "changing", p.changing);
	act_json_bool(&j, "oscillating", p.oscillating);
	act_json_bool(&j, "override", p.override);
	act_json_bool(&j, "fault", p.fault);
	act_json_str(&j, "basis", act_basis_name(p.basis));
	act_json_str(&j, "last_state", act_state_name(p.last_state));
	return act_json_end(&j);
}

static uint8_t values(const uint8_t page[8], struct act_value *out, uint8_t cap)
{
	struct radiant_act_fan_page1 p;
	uint8_t n = 0u;

	if (page[0] != RADIANT_ACT_PAGE_STATE || radiant_act_fan_page1_decode(page, &p) != 0) {
		return 0u;
	}
	act_value_put(out, &n, cap, ACT_FIELD_MAIN, RADIANT_FIELD_PERCENTAGE, 0, p.speed);
	if (p.request_present) {
		act_value_put(out, &n, cap, ACT_FIELD_REQUESTED, RADIANT_FIELD_PERCENTAGE, 0,
			      p.requested);
	}
	act_value_put(out, &n, cap, ACT_FIELD_MODE, RADIANT_FIELD_ENUM_GENERIC, 0, p.mode);
	act_value_put(out, &n, cap, ACT_FIELD_MOVING, RADIANT_FIELD_BOOLEAN_STATE, 0, p.changing);
	act_value_put(out, &n, cap, ACT_FIELD_FAULT, RADIANT_FIELD_BOOLEAN_STATE, 0, p.fault);
	act_value_put(out, &n, cap, ACT_FIELD_LAST_STATE, RADIANT_FIELD_ENUM_GENERIC, 0,
		      p.last_state);
	act_value_put(out, &n, cap, ACT_FIELD_OVERRIDE, RADIANT_FIELD_BOOLEAN_STATE, 0,
		      p.override);
	act_value_put(out, &n, cap, ACT_FIELD_KIND_0, RADIANT_FIELD_ONOFF, 0, p.oscillating);
	return n;
}

/* "speed <0-100>" (SET_SPEED is MOVE_TO), "oscillation on|off". */
static int command(const char *w, size_t wl, const char *a, size_t al, uint8_t reason,
		   uint8_t seq, uint8_t body[RADIANT_ACT_BODY_MAX])
{
	const char *tok;
	size_t tl;
	int32_t v;

	(void)seq;
	if (act_word_is(w, wl, "speed")) {
		if (!act_token(&a, &al, &tok, &tl) || act_parse_int(tok, tl, 0, 100, &v) != 0 ||
		    act_token(&a, &al, &tok, &tl)) {
			return -EINVAL;
		}
		return (int)radiant_act_fan_set_speed_body((uint8_t)v, reason, body);
	}
	if (act_word_is(w, wl, "oscillation")) {
		bool on;

		if (!act_token(&a, &al, &tok, &tl)) {
			return -EINVAL;
		}
		if (act_word_is(tok, tl, "on")) {
			on = true;
		} else if (act_word_is(tok, tl, "off")) {
			on = false;
		} else {
			return -EINVAL;
		}
		if (act_token(&a, &al, &tok, &tl)) {
			return -EINVAL;
		}
		return (int)radiant_act_fan_set_oscillation_body(on, reason, body);
	}
	return -ENOENT;
}

const struct act_kind act_kind_fan = {
	.name = "fan",
	.kind = RADIANT_ACT_KIND_FAN,
	.device_type = RADIANT_ACT_FAN_DEVICE_TYPE,
	.period = RADIANT_ACT_FAN_PERIOD,
	.record_page = 2u,
	.state_json = state_json,
	.values = values,
	.command = command,
};
