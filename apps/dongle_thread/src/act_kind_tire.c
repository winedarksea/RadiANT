/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_kind_tire.c - the tire pressure actuator (kind 5, device type 0x65)
 * as the dongle sees it: pages 1 and 2 (docs/radiant-future-components.md
 * 5.10) and set_pressure (5.14: hPa, gauge). See act_kind.h.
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

/* How old a reading may be and still go on the sample bus as the tire's
 * pressure: the step basis age's default (parameter 23, 10 s), the age at
 * which the tire itself calls its reading *stale* (5.6). */
#define TIRE_FRESH_MS 10000u

static uint8_t values(const uint8_t page[8], struct act_value *out, uint8_t cap)
{
	struct radiant_act_tire_p1 p;
	uint8_t n = 0u;

	if (page[0] != RADIANT_ACT_PAGE_STATE || radiant_act_tire_p1_decode(page, &p) != 0) {
		return 0u;
	}
	/* hPa is 10^2 Pa. FC 5.3's validity: a valid or provisional reading
	 * is a measurement, an unavailable or faulted one is not (its age is
	 * main_fresh()'s, from page 2). The raw validity goes either way. */
	if (pressure_known(p.pressure) && (p.validity == RADIANT_ACT_TIRE_V_VALID ||
					   p.validity == RADIANT_ACT_TIRE_V_PROVISIONAL)) {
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

/* Page 1's pressure is a fresh measurement only with page 2 of the same
 * SEQ (5.10: page 2 joins page 1 by SEQ) whose measurement age (byte 7,
 * 0.25 s, 0xFC saturated) plus the time since that page is within
 * TIRE_FRESH_MS; until such a page 2 comes, it waits (review 12: a reading
 * the tire no longer refreshes is not reposted as new). */
static bool main_fresh(const uint8_t page1[8], const uint8_t *age_page, uint32_t since_ms)
{
	struct radiant_act_tire_p2 p;

	if (age_page == NULL || radiant_act_tire_p2_decode(age_page, &p) != 0 ||
	    p.seq != (page1[1] & 0x0Fu) || p.measurement_age >= 0xFCu) {
		return false;
	}
	return (uint64_t)p.measurement_age * 250u + since_ms <= TIRE_FRESH_MS;
}

/* Page 1 by tools/ant_component.py's decode_page names (the MQTT state
 * document; the sequence nibble left out). */
static const struct act_field page1[] = {
	{ "activity", 1, 4, 4, false },
	{ "pressure", 2, 0, 16, false },
	{ "target", 4, 0, 16, false },
	{ "validity", 6, 0, 2, false },
	{ "target_set", 6, 2, 1, false },
	{ "fault", 6, 3, 1, false },
	{ "locked", 6, 4, 1, false },
	{ "mode", 6, 5, 3, false },
};

/* The kind's Control Point commands by tools/ant_component_control.py's
 * step names (also "tire_<name>"). */
static const struct act_op ops[] = {
	{ "set_pressure", 0x10u, 0u, 2, { 0x02u, 0x29u } },
};

/* The value lengths of the kind's parameters 16 and up (Set Parameter). */
static const uint8_t param_w[] = { 2, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2 };

const struct act_kind act_kind_tire = {
	.name = "tire",
	.kind = RADIANT_ACT_KIND_TIRE,
	.device_type = RADIANT_ACT_TIRE_DEVICE_TYPE,
	.period = 4096u,
	.record_page = 6u,
	.page1 = page1,
	.npage1 = ARRAY_LEN(page1),
	.prefix = "tire",
	.ops = ops,
	.nops = ARRAY_LEN(ops),
	.param_w = param_w,
	.nparam_w = ARRAY_LEN(param_w),
	.values = values,
	.main_fresh = main_fresh,
	.main_fresh_ms = TIRE_FRESH_MS,
};
