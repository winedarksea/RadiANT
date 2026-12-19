/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind_dropper.c - a dropper seatpost (kind 1, device type 0x73) as the
 * dongle sees it: pages 1 and 2 (docs/radiant-actuator.md 24.2) and the
 * command release (24.3). See act_kind.h.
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

/* Page 1 by tools/ant_component.py's decode_page names (the MQTT state
 * document; the sequence nibble left out). */
static const struct act_field page1[] = {
	{ "mode", 1, 4, 4, false },
	{ "position", 2, 0, 8, false },
	{ "requested", 3, 0, 8, false },
	{ "release", 4, 0, 3, false },
	{ "moving", 4, 3, 1, false },
	{ "fault", 4, 4, 1, false },
	{ "override", 4, 5, 1, false },
	{ "request_present", 4, 6, 1, false },
	{ "locked", 4, 7, 1, false },
	{ "last_state", 5, 0, 4, false },
	{ "last_slot", 5, 4, 4, false },
	{ "basis", 6, 0, 2, false },
	{ "at_fallback", 6, 2, 1, false },
};

/* The kind's Control Point commands by tools/ant_component_control.py's
 * step names (also "dropper_<name>"). */
static const struct act_op ops[] = {
	{ "release", 0x10u, 0u, 3, { 0x01u, 0x02u, 0x29u } },
};

/* The value lengths of the kind's parameters 16 and up (Set Parameter). */
static const uint8_t param_w[] = { 1, 2, 2, 1 };

const struct act_kind act_kind_dropper = {
	.name = "dropper",
	.kind = RADIANT_ACT_KIND_DROPPER,
	.device_type = RADIANT_ACT_DROPPER_DEVICE_TYPE,
	.period = RADIANT_ACT_PERIOD_STANDBY,
	.record_page = 3u,
	.page1 = page1,
	.npage1 = ARRAY_LEN(page1),
	.prefix = "dropper",
	.ops = ops,
	.nops = ARRAY_LEN(ops),
	.param_w = param_w,
	.nparam_w = ARRAY_LEN(param_w),
	.values = values,
};
