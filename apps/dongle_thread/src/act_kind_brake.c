/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind_brake.c - the brake (kind 3, device type 0x63) as the dongle
 * sees it: pages 1 and 2 (docs/radiant-future-components.md 3.6), the
 * application signal for the brake-light relay (3.8), and the word "abs"
 * (SET_ABS_MODE, 3.12). A brake reports and never actuates (3.1): its only
 * commands are the ABS mode and the common ones. See act_kind.h.
 *
 * Provenance: this project's own specification; the codec is
 * radiant_act_brake.h's.
 */
#include <errno.h>

#include <radiant/radiant_act_brake.h>
#include <radiant/radiant_bridge.h>

#include "act_kind.h"

#define SIGNAL_RELEASED 0u
#define SIGNAL_APPLIED  1u

/* Engagement when the brake reports it, else demand (3.3): 1, 0, or -1. */
static int applied_of(const struct radiant_act_brake_p1 *p)
{
	if (p->engagement <= SIGNAL_APPLIED) {
		return p->engagement == SIGNAL_APPLIED ? 1 : 0;
	}
	if (p->demand <= SIGNAL_APPLIED) {
		return p->demand == SIGNAL_APPLIED ? 1 : 0;
	}
	return -1;
}

static int applied(const uint8_t page[8])
{
	struct radiant_act_brake_p1 p;

	if (page[0] != RADIANT_ACT_PAGE_STATE || radiant_act_brake_p1_decode(page, &p) != 0) {
		return -1;
	}
	return applied_of(&p);
}

static const char *signal_name(uint8_t s)
{
	static const char *const names[] = { "released", "applied", "not_available",
					     "not_supported" };

	return names[s & 3u];
}

static int state_json(const uint8_t page[8], char *out, size_t cap)
{
	struct act_json j;

	act_json_init(&j, out, cap);
	if (page[0] == RADIANT_ACT_PAGE_STATE) {
		struct radiant_act_brake_p1 p;

		if (radiant_act_brake_p1_decode(page, &p) != 0) {
			return 0;
		}
		act_json_str(&j, "demand", signal_name(p.demand));
		act_json_str(&j, "engagement", signal_name(p.engagement));
		act_json_int(&j, "applications", p.count);
		act_json_int(&j, "change_age_ms", (int64_t)p.change_age * 10);
		if (p.effort <= 100u) {
			act_json_int(&j, "effort", p.effort);
		}
		act_json_int(&j, "abs", p.abs);
		act_json_bool(&j, "fault", p.fault);
		act_json_bool(&j, "calibration_needed", p.calibration_needed);
		return act_json_end(&j);
	}
	if (page[0] == 2u) {
		struct radiant_act_brake_p2 p;

		if (radiant_act_brake_p2_decode(page, &p) != 0) {
			return 0;
		}
		act_json_int(&j, "abs_mode", p.abs_mode);
		act_json_int(&j, "abs_category", p.category);
		act_json_int(&j, "abs_episodes", p.episodes);
		act_json_int(&j, "abs_cycles", p.cycles);
		act_json_int(&j, "wheel_lifts", p.wheel_lift);
		return act_json_end(&j);
	}
	return 0;
}

static uint8_t values(const uint8_t page[8], struct act_value *out, uint8_t cap)
{
	struct radiant_act_brake_p1 p;
	uint8_t n = 0u;
	int a;

	if (page[0] != RADIANT_ACT_PAGE_STATE || radiant_act_brake_p1_decode(page, &p) != 0) {
		return 0u;
	}
	a = applied_of(&p);
	if (a >= 0) {
		act_value_put(out, &n, cap, ACT_FIELD_MAIN, RADIANT_FIELD_BOOLEAN_STATE, 0, a);
	}
	act_value_put(out, &n, cap, ACT_FIELD_FAULT, RADIANT_FIELD_BOOLEAN_STATE, 0, p.fault);
	act_value_put(out, &n, cap, ACT_FIELD_KIND_0, RADIANT_FIELD_ENUM_GENERIC, 0, p.demand);
	act_value_put(out, &n, cap, ACT_FIELD_KIND_0 + 1u, RADIANT_FIELD_ENUM_GENERIC, 0,
		      p.engagement);
	if (p.effort <= 100u) {
		act_value_put(out, &n, cap, ACT_FIELD_KIND_0 + 2u, RADIANT_FIELD_PERCENTAGE, 0,
			      p.effort);
	}
	act_value_put(out, &n, cap, ACT_FIELD_KIND_0 + 3u, RADIANT_FIELD_ENUM_GENERIC, 0, p.abs);
	return n;
}

/* "abs <mode>": SET_ABS_MODE, the maker's mode number. */
static int command(const char *w, size_t wl, const char *a, size_t al, uint8_t reason,
		   uint8_t seq, uint8_t body[RADIANT_ACT_BODY_MAX])
{
	const char *tok;
	size_t tl;
	int32_t v;

	(void)seq;
	if (!act_word_is(w, wl, "abs")) {
		return -ENOENT;
	}
	if (!act_token(&a, &al, &tok, &tl) || act_parse_int(tok, tl, 0, 254, &v) != 0 ||
	    act_token(&a, &al, &tok, &tl)) {
		return -EINVAL;
	}
	body[0] = RADIANT_ACT_BRAKE_OP_SET_ABS_MODE;
	body[1] = (uint8_t)v;
	body[2] = reason;
	return 3;
}

const struct act_kind act_kind_brake = {
	.name = "brake",
	.kind = RADIANT_ACT_KIND_BRAKE,
	.device_type = 0x63u,
	.period = 4096u,
	.record_page = 6u,
	.state_json = state_json,
	.values = values,
	.command = command,
	.applied = applied,
};
