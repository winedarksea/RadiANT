/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind_tire.c - the tire pressure actuator (kind 5, device type 0x65)
 * as the dongle sees it: pages 1 and 2 (docs/radiant-future-components.md
 * 5.10) and the word "pressure" (SET_PRESSURE, 5.14: hPa, gauge). See
 * act_kind.h.
 *
 * Provenance: this project's own specification; the codec is
 * radiant_act_tire.h's.
 */
#include <errno.h>

#include <radiant/radiant_act_tire.h>
#include <radiant/radiant_bridge.h>

#include "act_kind.h"

/* A pressure the page carries as a value (the sentinels are 0xFFFD up). */
static bool pressure_known(uint16_t v)
{
	return v < 0xFFFDu;
}

static int state_json(const uint8_t page[8], char *out, size_t cap)
{
	struct act_json j;

	act_json_init(&j, out, cap);
	if (page[0] == RADIANT_ACT_PAGE_STATE) {
		struct radiant_act_tire_p1 p;

		if (radiant_act_tire_p1_decode(page, &p) != 0) {
			return 0;
		}
		if (pressure_known(p.pressure)) {
			act_json_int(&j, "pressure_hpa", p.pressure);
		}
		if (p.target_set && pressure_known(p.target)) {
			act_json_int(&j, "target_hpa", p.target);
		}
		act_json_str(&j, "validity", act_validity_name(p.validity));
		act_json_int(&j, "mode", p.mode);
		act_json_int(&j, "activity", p.activity);
		act_json_bool(&j, "locked", p.locked);
		act_json_bool(&j, "fault", p.fault);
		return act_json_end(&j);
	}
	if (page[0] == 2u) {
		struct radiant_act_tire_p2 p;

		if (radiant_act_tire_p2_decode(page, &p) != 0) {
			return 0;
		}
		act_json_int(&j, "source", p.source);
		if (pressure_known(p.verified)) {
			act_json_int(&j, "verified_hpa", p.verified);
			act_json_int(&j, "verified_age_s", p.verified_age);
		}
		act_json_str(&j, "last_state", act_state_name(p.last_state));
		act_json_bool(&j, "limits_set", p.limits_set);
		act_json_int(&j, "measurement_age_ms", (int64_t)p.measurement_age * 250);
		return act_json_end(&j);
	}
	return 0;
}

static uint8_t values(const uint8_t page[8], struct act_value *out, uint8_t cap)
{
	struct radiant_act_tire_p1 p;
	uint8_t n = 0u;

	if (page[0] != RADIANT_ACT_PAGE_STATE || radiant_act_tire_p1_decode(page, &p) != 0) {
		return 0u;
	}
	/* hPa is 10^2 Pa; a stale or invalid measurement posts nothing. */
	if (pressure_known(p.pressure) && p.validity <= 1u) {
		act_value_put(out, &n, cap, ACT_FIELD_MAIN, RADIANT_FIELD_PRESSURE, 2, p.pressure);
	}
	if (p.target_set && pressure_known(p.target)) {
		act_value_put(out, &n, cap, ACT_FIELD_REQUESTED, RADIANT_FIELD_PRESSURE, 2,
			      p.target);
	}
	act_value_put(out, &n, cap, ACT_FIELD_MODE, RADIANT_FIELD_ENUM_GENERIC, 0, p.mode);
	act_value_put(out, &n, cap, ACT_FIELD_FAULT, RADIANT_FIELD_BOOLEAN_STATE, 0, p.fault);
	act_value_put(out, &n, cap, ACT_FIELD_LOCKED, RADIANT_FIELD_BOOLEAN_STATE, 0, p.locked);
	act_value_put(out, &n, cap, ACT_FIELD_KIND_0, RADIANT_FIELD_ENUM_GENERIC, 0, p.validity);
	return n;
}

/* "pressure <hPa>": SET_PRESSURE, gauge. */
static int command(const char *w, size_t wl, const char *a, size_t al, uint8_t reason,
		   uint8_t seq, uint8_t body[RADIANT_ACT_BODY_MAX])
{
	const char *tok;
	size_t tl;
	int32_t v;

	(void)seq;
	if (!act_word_is(w, wl, "pressure")) {
		return -ENOENT;
	}
	if (!act_token(&a, &al, &tok, &tl) || act_parse_int(tok, tl, 0, 0xFFFC, &v) != 0 ||
	    act_token(&a, &al, &tok, &tl)) {
		return -EINVAL;
	}
	body[0] = RADIANT_ACT_OP_TIRE_SET_PRESSURE;
	body[1] = (uint8_t)v;
	body[2] = (uint8_t)(v >> 8);
	body[3] = reason;
	return 4;
}

const struct act_kind act_kind_tire = {
	.name = "tire",
	.kind = RADIANT_ACT_KIND_TIRE,
	.device_type = RADIANT_ACT_TIRE_DEVICE_TYPE,
	.period = 4096u,
	.record_page = 6u,
	.state_json = state_json,
	.values = values,
	.command = command,
};
