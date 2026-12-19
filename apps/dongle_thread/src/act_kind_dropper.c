/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind_dropper.c - a dropper seatpost (kind 1, device type 0x73) as the
 * dongle sees it: pages 1 and 2 (docs/radiant-actuator.md 24.2) and the
 * words "release", "drop" and "extend" (24.3). See act_kind.h.
 *
 * Provenance: this project's own specification; the codec is
 * radiant_act_dropper.h's.
 */
#include <errno.h>

#include <radiant/radiant_act_dropper.h>
#include <radiant/radiant_bridge.h>

#include "act_kind.h"

#define SEMANTIC_LOWERED  0u
#define SEMANTIC_EXTENDED 1u

static int state_json(const uint8_t page[8], char *out, size_t cap)
{
	struct act_json j;

	act_json_init(&j, out, cap);
	if (page[0] == RADIANT_ACT_PAGE_STATE) {
		struct radiant_act_dropper_page1 p;

		if (radiant_act_dropper_page1_decode(page, &p) != 0) {
			return 0;
		}
		if (p.position <= 100u) {
			act_json_int(&j, "position", p.position);
		}
		if (p.request_present) {
			act_json_int(&j, "requested", p.requested);
		}
		act_json_int(&j, "mode", p.mode);
		act_json_int(&j, "release", p.release);
		act_json_bool(&j, "moving", p.moving);
		act_json_bool(&j, "locked", p.locked);
		act_json_bool(&j, "override", p.override);
		act_json_bool(&j, "fault", p.fault);
		act_json_str(&j, "basis", act_basis_name(p.basis));
		act_json_str(&j, "last_state", act_state_name(p.last_state));
		return act_json_end(&j);
	}
	if (page[0] == 2u) {
		struct radiant_act_dropper_page2 p;

		if (radiant_act_dropper_page2_decode(page, &p) != 0) {
			return 0;
		}
		if (p.height < 0xFFFDu) {
			act_json_int(&j, "height_01mm", p.height);
		}
		if (p.travel != 0xFFFFu) {
			act_json_int(&j, "travel_01mm", p.travel);
		}
		act_json_int(&j, "releases", p.release_count);
		return act_json_end(&j);
	}
	return 0;
}

static uint8_t values(const uint8_t page[8], struct act_value *out, uint8_t cap)
{
	struct radiant_act_dropper_page1 p;
	uint8_t n = 0u;

	if (page[0] != RADIANT_ACT_PAGE_STATE ||
	    radiant_act_dropper_page1_decode(page, &p) != 0) {
		return 0u;
	}
	if (p.position <= 100u) {
		act_value_put(out, &n, cap, ACT_FIELD_MAIN, RADIANT_FIELD_PERCENTAGE, 0, p.position);
	}
	if (p.request_present && p.requested <= 100u) {
		act_value_put(out, &n, cap, ACT_FIELD_REQUESTED, RADIANT_FIELD_PERCENTAGE, 0,
			      p.requested);
	}
	act_value_put(out, &n, cap, ACT_FIELD_MODE, RADIANT_FIELD_ENUM_GENERIC, 0, p.mode);
	act_value_put(out, &n, cap, ACT_FIELD_MOVING, RADIANT_FIELD_BOOLEAN_STATE, 0, p.moving);
	act_value_put(out, &n, cap, ACT_FIELD_FAULT, RADIANT_FIELD_BOOLEAN_STATE, 0, p.fault);
	act_value_put(out, &n, cap, ACT_FIELD_LAST_STATE, RADIANT_FIELD_ENUM_GENERIC, 0,
		      p.last_state);
	act_value_put(out, &n, cap, ACT_FIELD_OVERRIDE, RADIANT_FIELD_BOOLEAN_STATE, 0,
		      p.override);
	act_value_put(out, &n, cap, ACT_FIELD_LOCKED, RADIANT_FIELD_BOOLEAN_STATE, 0, p.locked);
	act_value_put(out, &n, cap, ACT_FIELD_KIND_0, RADIANT_FIELD_ENUM_GENERIC, 0, p.release);
	return n;
}

/* "release [latched | momentary | timed <0.1 s> | targeted <%>]",
 * "drop" (SET_POSITION lowered), "extend" (SET_POSITION extended). */
static int command(const char *w, size_t wl, const char *a, size_t al, uint8_t reason,
		   uint8_t seq, uint8_t body[RADIANT_ACT_BODY_MAX])
{
	const char *tok;
	size_t tl;
	int32_t v;

	(void)seq;
	if (act_word_is(w, wl, "drop") || act_word_is(w, wl, "extend")) {
		if (act_token(&a, &al, &tok, &tl)) {
			return -EINVAL;
		}
		return (int)radiant_act_dropper_set_position_body(
			act_word_is(w, wl, "drop") ? SEMANTIC_LOWERED : SEMANTIC_EXTENDED, reason,
			body);
	}
	if (!act_word_is(w, wl, "release")) {
		return -ENOENT;
	}
	if (!act_token(&a, &al, &tok, &tl)) {
		return (int)radiant_act_dropper_release_body(RADIANT_ACT_DROPPER_REL_DEFAULT,
							     0xFFFFu, reason, body);
	}
	if (act_word_is(tok, tl, "latched") || act_word_is(tok, tl, "momentary")) {
		uint8_t kind = act_word_is(tok, tl, "latched") ? RADIANT_ACT_DROPPER_REL_LATCHED
							       : RADIANT_ACT_DROPPER_REL_MOMENTARY;

		if (act_token(&a, &al, &tok, &tl)) {
			return -EINVAL;
		}
		return (int)radiant_act_dropper_release_body(kind, 0xFFFFu, reason, body);
	}
	if (act_word_is(tok, tl, "timed")) {
		if (!act_token(&a, &al, &tok, &tl) || act_parse_int(tok, tl, 1, 0xFFFC, &v) != 0 ||
		    act_token(&a, &al, &tok, &tl)) {
			return -EINVAL;
		}
		return (int)radiant_act_dropper_release_body(RADIANT_ACT_DROPPER_REL_TIMED,
							     (uint16_t)v, reason, body);
	}
	if (act_word_is(tok, tl, "targeted")) {
		if (!act_token(&a, &al, &tok, &tl) || act_parse_int(tok, tl, 0, 100, &v) != 0 ||
		    act_token(&a, &al, &tok, &tl)) {
			return -EINVAL;
		}
		return (int)radiant_act_dropper_release_body(RADIANT_ACT_DROPPER_REL_TARGETED,
							     (uint16_t)(0xFF00u | (uint16_t)v),
							     reason, body);
	}
	return -EINVAL;
}

const struct act_kind act_kind_dropper = {
	.name = "dropper",
	.kind = RADIANT_ACT_KIND_DROPPER,
	.device_type = RADIANT_ACT_DROPPER_DEVICE_TYPE,
	.period = RADIANT_ACT_PERIOD_STANDBY,
	.record_page = 3u,
	.state_json = state_json,
	.values = values,
	.command = command,
};
