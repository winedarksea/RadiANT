/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind_strength.c - a strength device (kind 6, device type 0x66) as
 * the dongle sees it: page 1 (docs/radiant-strength.md 4.2; no mode and no
 * last procedure there) and the commands of 4.7. See act_kind.h.
 *
 * Provenance: this project's own specification; the opcodes are
 * radiant_act_strength.h's.
 */
#include <errno.h>

#include <radiant/radiant_act_strength.h>
#include <radiant/radiant_bridge.h>

#include "act_kind.h"

#define F_SET_IN_PROGRESS 0x01u
#define F_LOAD_ENGAGED    0x02u
#define F_FAULT           0x04u
#define F_CALIBRATING     0x08u
#define F_NOT_COUNTED     0x10u
#define F_ATTEMPT_SEEN    0x20u
#define F_SET_SEEN        0x40u

static uint8_t values(const uint8_t page[8], struct act_value *out, uint8_t cap)
{
	uint8_t n = 0u;

	if (page[0] != RADIANT_ACT_PAGE_STATE) {
		return 0u;
	}
	/* Reps of the current set: a count that restarts with each set, so an
	 * enum value, not an accumulating event count. */
	act_value_put(out, &n, cap, ACT_FIELD_MAIN, RADIANT_FIELD_ENUM_GENERIC, 0, page[4]);
	act_value_put(out, &n, cap, ACT_FIELD_FAULT, RADIANT_FIELD_BOOLEAN_STATE, 0,
		      (page[5] & F_FAULT) != 0u);
	act_value_put(out, &n, cap, ACT_FIELD_KIND_0, RADIANT_FIELD_ENUM_GENERIC, 0, page[1] >> 4);
	act_value_put(out, &n, cap, ACT_FIELD_KIND_0 + 1u, RADIANT_FIELD_BOOLEAN_STATE, 0,
		      (page[5] & F_SET_IN_PROGRESS) != 0u);
	if (page[6] <= 100u) {
		act_value_put(out, &n, cap, ACT_FIELD_KIND_0 + 2u, RADIANT_FIELD_PERCENTAGE, 0,
			      page[6]);
	}
	return n;
}

/* Page 1 by tools/ant_component.py's decode_page names (the MQTT state
 * document; the sequence nibble left out). */
static const struct act_field page1[] = {
	{ "phase", 1, 4, 4, false },
	{ "last_attempt_lo", 2, 0, 8, false },
	{ "set_lo", 3, 0, 8, false },
	{ "reps", 4, 0, 8, false },
	{ "set_in_progress", 5, 0, 1, false },
	{ "load_engaged", 5, 1, 1, false },
	{ "fault", 5, 2, 1, false },
	{ "calibrating", 5, 3, 1, false },
	{ "last_not_counted", 5, 4, 1, false },
	{ "attempt_finalized", 5, 5, 1, false },
	{ "set_started", 5, 6, 1, false },
	{ "velocity_loss", 6, 0, 8, false },
};

/* The kind's Control Point commands by tools/ant_component_control.py's
 * step names (also "strength_<name>"). */
static const struct act_op ops[] = {
	{ "start_set", 0x10u, 0u, 1, { 0x01u } },
	{ "end_set", 0x11u, 0u, 0, {  } },
	{ "set_exercise", 0x12u, 0u, 2, { 0x02u, 0x02u } },
	{ "record_load", 0x13u, 0u, 3, { 0x02u, 0x02u, 0x02u } },
	{ "set_type", 0x14u, 0u, 1, { 0x01u } },
	{ "tare", 0x15u, 0u, 0, {  } },
};

/* The value lengths of the kind's parameters 16 and up (Set Parameter). */
static const uint8_t param_w[] = { 2, 1, 1, 2, 2 };

const struct act_kind act_kind_strength = {
	.name = "strength",
	.kind = RADIANT_ACT_KIND_STRENGTH,
	.device_type = 0x66u,
	.period = 4096u,
	.record_page = 8u,
	.page1 = page1,
	.npage1 = ARRAY_LEN(page1),
	.prefix = "strength",
	.ops = ops,
	.nops = ARRAY_LEN(ops),
	.param_w = param_w,
	.nparam_w = ARRAY_LEN(param_w),
	.values = values,
};
