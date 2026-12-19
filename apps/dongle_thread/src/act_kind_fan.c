/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind_fan.c - the fan (kind 8, device type 0x62) as the dongle sees it:
 * page 1 (docs/radiant-future-components.md 12.8) and set_oscillation
 * (12.5); the speed is move_to. See act_kind.h.
 *
 * Provenance: this project's own specification; the codec is
 * radiant_act_fan.h's.
 */
#include <errno.h>

#include <radiant/radiant_act_fan.h>
#include <radiant/radiant_bridge.h>

#include "act_kind.h"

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

/* Page 1 by tools/ant_component.py's decode_page names (the MQTT state
 * document; the sequence nibble left out). */
static const struct act_field page1[] = {
	{ "mode", 1, 4, 4, false },
	{ "requested", 2, 0, 8, false },
	{ "speed", 3, 0, 8, false },
	{ "basis", 4, 0, 2, false },
	{ "changing", 4, 2, 1, false },
	{ "fault", 4, 3, 1, false },
	{ "override", 4, 4, 1, false },
	{ "at_fallback", 4, 5, 1, false },
	{ "request_present", 4, 6, 1, false },
	{ "oscillating", 4, 7, 1, false },
	{ "last_state", 5, 0, 4, false },
	{ "decision_reason", 6, 0, 8, false },
};

/* The kind's Control Point commands by tools/ant_component_control.py's
 * step names (also "fan_<name>"). */
static const struct act_op ops[] = {
	{ "set_oscillation", 0x10u, 0u, 2, { 0x01u, 0x29u } },
};

/* The value lengths of the kind's parameters 16 and up (Set Parameter). */
static const uint8_t param_w[] = { 1 };

const struct act_kind act_kind_fan = {
	.name = "fan",
	.kind = RADIANT_ACT_KIND_FAN,
	.device_type = RADIANT_ACT_FAN_DEVICE_TYPE,
	.period = RADIANT_ACT_FAN_PERIOD,
	.record_page = 2u,
	.page1 = page1,
	.npage1 = ARRAY_LEN(page1),
	.prefix = "fan",
	.ops = ops,
	.nops = ARRAY_LEN(ops),
	.param_w = param_w,
	.nparam_w = ARRAY_LEN(param_w),
	.values = values,
};
