/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind_shifting.c - the gear changer (kind 7, device type 0x67) as the
 * dongle sees it: pages 1 and 2 (docs/radiant-shifting.md) and its
 * commands shift, set_gear, gc_toggle (the front toggle; "toggle" is the
 * common one), recover and trim. See act_kind.h. Records ride on page 3,
 * the standby grid's 8190 as the dropper's.
 *
 * Provenance: this project's own specification; the codec is
 * radiant_act_shifting.h's.
 */
#include <errno.h>

#include <radiant/radiant_act_shifting.h>
#include <radiant/radiant_bridge.h>

#include "act_kind.h"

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

/* Page 1 by tools/ant_component.py's decode_page names (the MQTT state
 * document; the sequence nibble left out). */
static const struct act_field page1[] = {
	{ "mode", 1, 4, 4, false },
	{ "gear", 2, 0, 8, false },
	{ "requested_gear", 3, 0, 8, false },
	{ "gear_count", 4, 0, 8, false },
	{ "basis", 5, 0, 2, false },
	{ "moving", 5, 2, 1, false },
	{ "fault", 5, 3, 1, false },
	{ "rider_override", 5, 4, 1, false },
	{ "request_present", 5, 5, 1, false },
	{ "hold_active", 5, 6, 1, false },
	{ "shift_count", 6, 0, 4, false },
	{ "last_procedure", 6, 4, 4, false },
};

/* The kind's Control Point commands by tools/ant_component_control.py's
 * step names (also "gc_<name>"). */
static const struct act_op ops[] = {
	{ "shift", 0x10u, 0u, 3, { 0x41u, 0x11u, 0x29u } },
	{ "set_gear", 0x11u, 0u, 2, { 0x01u, 0x29u } },
	{ "toggle", 0x12u, ACT_OP_PREFIXED, 2, { 0x41u, 0x29u } },
	{ "recover", 0x13u, 0u, 1, { 0x29u } },
	{ "trim", 0x14u, 0u, 3, { 0x41u, 0x11u, 0x29u } },
};

/* The value lengths of the kind's parameters 16 and up (Set Parameter). */
static const uint8_t param_w[] = { 1, 5, 1, 1, 1, 1, 1, 1, 1, 1, 1 };

const struct act_kind act_kind_shifting = {
	.name = "gear_changer",
	.kind = RADIANT_ACT_KIND_GEAR_CHANGER,
	.device_type = RADIANT_ACT_SHIFTING_DEVICE_TYPE,
	.period = RADIANT_ACT_PERIOD_STANDBY,
	.record_page = 3u,
	.page1 = page1,
	.npage1 = ARRAY_LEN(page1),
	.prefix = "gc",
	.ops = ops,
	.nops = ARRAY_LEN(ops),
	.param_w = param_w,
	.nparam_w = ARRAY_LEN(param_w),
	.values = values,
};
