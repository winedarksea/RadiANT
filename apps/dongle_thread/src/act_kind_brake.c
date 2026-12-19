/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind_brake.c - the brake (kind 3, device type 0x63) as the dongle
 * sees it: pages 1 and 2 (docs/radiant-future-components.md 3.6), the
 * application signal for the brake-light relay (3.8), and set_abs_mode
 * (3.12). A brake reports and never actuates (3.1): its only commands are
 * the ABS mode and the common ones. See act_kind.h.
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

/* Page 1 by tools/ant_component.py's decode_page names (the MQTT state
 * document; the sequence nibble left out). */
static const struct act_field page1[] = {
	{ "demand", 1, 4, 2, false },
	{ "engagement", 1, 6, 2, false },
	{ "count", 2, 0, 16, false },
	{ "change_age", 4, 0, 8, false },
	{ "effort", 5, 0, 8, false },
	{ "abs", 6, 0, 3, false },
	{ "fault", 6, 3, 1, false },
	{ "calibration_needed", 6, 4, 1, false },
};

/* The kind's Control Point commands by tools/ant_component_control.py's
 * step names (also "brake_<name>"). */
static const struct act_op ops[] = {
	{ "set_abs_mode", 0x10u, 0u, 2, { 0x01u, 0x29u } },
};

/* The value lengths of the kind's parameters 16 and up (Set Parameter). */
static const uint8_t param_w[] = { 1, 2, 1, 2, 2, 1 };

const struct act_kind act_kind_brake = {
	.name = "brake",
	.kind = RADIANT_ACT_KIND_BRAKE,
	.device_type = 0x63u,
	.period = 4096u,
	.record_page = 6u,
	.page1 = page1,
	.npage1 = ARRAY_LEN(page1),
	.prefix = "brake",
	.ops = ops,
	.nops = ARRAY_LEN(ops),
	.param_w = param_w,
	.nparam_w = ARRAY_LEN(param_w),
	.values = values,
	.applied = applied,
};
