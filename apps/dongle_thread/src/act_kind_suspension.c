/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind_suspension.c - a suspension element (kind 2, device type 0x74)
 * as the dongle sees it: pages 1 and 2 (docs/radiant-actuator.md 25.2) and
 * the word "setting" (SET_POSITION by semantic id, 25.3); "step" and
 * "toggle" are the common words. See act_kind.h.
 *
 * Provenance: this project's own specification; the codec is
 * radiant_act_suspension.h's.
 */
#include <errno.h>

#include <radiant/radiant_act_suspension.h>
#include <radiant/radiant_bridge.h>

#include "act_kind.h"

static int state_json(const uint8_t page[8], char *out, size_t cap)
{
	struct act_json j;

	act_json_init(&j, out, cap);
	if (page[0] == RADIANT_ACT_PAGE_STATE) {
		struct radiant_act_susp_page1 p;

		if (radiant_act_susp_page1_decode(page, &p) != 0) {
			return 0;
		}
		act_json_int(&j, "setting", p.setting);
		if (p.request_present) {
			act_json_int(&j, "requested", p.requested);
		}
		act_json_int(&j, "mode", p.mode);
		act_json_bool(&j, "changing", p.changing);
		act_json_bool(&j, "locked", p.locked);
		act_json_bool(&j, "override", p.override);
		act_json_bool(&j, "fault", p.fault);
		act_json_str(&j, "last_state", act_state_name(p.last_state));
		return act_json_end(&j);
	}
	if (page[0] == 2u) {
		struct radiant_act_susp_page2 p;

		if (radiant_act_susp_page2_decode(page, &p) != 0) {
			return 0;
		}
		if (p.t.pct <= 100u) {
			act_json_int(&j, "travel_pct", p.t.pct);
		}
		act_json_int(&j, "travel_01mm", p.t.travel);
		return act_json_end(&j);
	}
	return 0;
}

static uint8_t values(const uint8_t page[8], struct act_value *out, uint8_t cap)
{
	struct radiant_act_susp_page1 p;
	uint8_t n = 0u;

	if (page[0] != RADIANT_ACT_PAGE_STATE || radiant_act_susp_page1_decode(page, &p) != 0) {
		return 0u;
	}
	act_value_put(out, &n, cap, ACT_FIELD_MAIN, RADIANT_FIELD_ENUM_GENERIC, 0, p.setting);
	if (p.request_present) {
		act_value_put(out, &n, cap, ACT_FIELD_REQUESTED, RADIANT_FIELD_ENUM_GENERIC, 0,
			      p.requested);
	}
	act_value_put(out, &n, cap, ACT_FIELD_MODE, RADIANT_FIELD_ENUM_GENERIC, 0, p.mode);
	act_value_put(out, &n, cap, ACT_FIELD_MOVING, RADIANT_FIELD_BOOLEAN_STATE, 0, p.changing);
	act_value_put(out, &n, cap, ACT_FIELD_FAULT, RADIANT_FIELD_BOOLEAN_STATE, 0, p.fault);
	act_value_put(out, &n, cap, ACT_FIELD_LAST_STATE, RADIANT_FIELD_ENUM_GENERIC, 0,
		      p.last_state);
	act_value_put(out, &n, cap, ACT_FIELD_OVERRIDE, RADIANT_FIELD_BOOLEAN_STATE, 0,
		      p.override);
	act_value_put(out, &n, cap, ACT_FIELD_LOCKED, RADIANT_FIELD_BOOLEAN_STATE, 0, p.locked);
	return n;
}

/* "setting <semantic id>": SET_POSITION. */
static int command(const char *w, size_t wl, const char *a, size_t al, uint8_t reason,
		   uint8_t seq, uint8_t body[RADIANT_ACT_BODY_MAX])
{
	const char *tok;
	size_t tl;
	int32_t v;

	(void)seq;
	if (!act_word_is(w, wl, "setting")) {
		return -ENOENT;
	}
	if (!act_token(&a, &al, &tok, &tl) || act_parse_int(tok, tl, 0, 255, &v) != 0 ||
	    act_token(&a, &al, &tok, &tl)) {
		return -EINVAL;
	}
	return (int)radiant_act_susp_set_position_body((uint8_t)v, reason, body);
}

const struct act_kind act_kind_suspension = {
	.name = "suspension",
	.kind = RADIANT_ACT_KIND_SUSPENSION,
	.device_type = RADIANT_ACT_SUSP_DEVICE_TYPE,
	.period = RADIANT_ACT_PERIOD_STANDBY,
	.record_page = 3u,
	.state_json = state_json,
	.values = values,
	.command = command,
};
