/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind_aero.c - an active aero element (kind 4, device type 0x64) as
 * the dongle sees it: page 1 (docs/radiant-future-components.md 4.8). It
 * has no command of its own (4.11): "move", "position", "lock" and the
 * rest are the common words. See act_kind.h.
 *
 * Provenance: this project's own specification; the codec is
 * radiant_act_aero.h's.
 */
#include <errno.h>

#include <radiant/radiant_act_aero.h>
#include <radiant/radiant_bridge.h>

#include "act_kind.h"

static const char *lock_name(uint8_t lock)
{
	static const char *const names[] = { "unlocked", "requested", "moving", "verified",
					     "not_verified", "failed" };

	return lock < 6u ? names[lock] : "unknown";
}

static int state_json(const uint8_t page[8], char *out, size_t cap)
{
	struct radiant_act_aero_page1 p;
	struct act_json j;

	if (page[0] != RADIANT_ACT_PAGE_STATE || radiant_act_aero_page1_decode(page, &p) != 0) {
		return 0;
	}
	act_json_init(&j, out, cap);
	if (p.position <= 100u) {
		act_json_int(&j, "position", p.position);
	}
	if (p.request_present) {
		act_json_int(&j, "requested", p.requested);
	}
	act_json_int(&j, "mode", p.mode);
	act_json_bool(&j, "moving", p.moving);
	act_json_str(&j, "lock", lock_name(p.lock));
	act_json_bool(&j, "override", p.override);
	act_json_bool(&j, "fault", p.fault);
	act_json_str(&j, "basis", act_basis_name(p.basis));
	act_json_str(&j, "last_state", act_state_name(p.last_state));
	return act_json_end(&j);
}

static uint8_t values(const uint8_t page[8], struct act_value *out, uint8_t cap)
{
	struct radiant_act_aero_page1 p;
	uint8_t n = 0u;

	if (page[0] != RADIANT_ACT_PAGE_STATE || radiant_act_aero_page1_decode(page, &p) != 0) {
		return 0u;
	}
	if (p.position <= 100u) {
		act_value_put(out, &n, cap, ACT_FIELD_MAIN, RADIANT_FIELD_PERCENTAGE, 0, p.position);
	}
	if (p.request_present) {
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
	act_value_put(out, &n, cap, ACT_FIELD_LOCKED, RADIANT_FIELD_BOOLEAN_STATE, 0,
		      p.lock == RADIANT_ACT_AERO_LOCK_VERIFIED ||
			      p.lock == RADIANT_ACT_AERO_LOCK_NOT_VERIFIED);
	act_value_put(out, &n, cap, ACT_FIELD_KIND_0, RADIANT_FIELD_ENUM_GENERIC, 0, p.lock);
	return n;
}

const struct act_kind act_kind_aero = {
	.name = "aero",
	.kind = RADIANT_ACT_KIND_AERO,
	.device_type = RADIANT_ACT_AERO_DEVICE_TYPE,
	.period = 4096u,
	.record_page = 2u,
	.state_json = state_json,
	.values = values,
	.command = NULL,
};
