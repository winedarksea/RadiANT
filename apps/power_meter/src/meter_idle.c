/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The power meter's idle decision and button toggle. See meter_idle.h.
 */

#include "meter_idle.h"

#include <stddef.h>

bool meter_idle_moving(bool crank_mode, uint16_t power_w, uint8_t cadence_rpm)
{
	if (power_w == 0u) {
		return false;
	}
	return !crank_mode || cadence_rpm != 0u;
}

void meter_idle_init(struct meter_idle *s, uint32_t sleep_s, uint32_t now_ms)
{
	/* The Kconfig range is 0..3600 s; 3600000 ms fits with room. */
	s->sleep_ms = sleep_s * 1000u;
	s->last_motion_ms = now_ms;
}

void meter_idle_rider_changed(struct meter_idle *s, uint32_t now_ms, bool was_moving)
{
	if (was_moving) {
		s->last_motion_ms = now_ms;
	}
}

enum meter_idle_verdict meter_idle_step(struct meter_idle *s, uint32_t now_ms, bool moving,
					bool prov_busy)
{
	if (moving) {
		s->last_motion_ms = now_ms;
		return METER_IDLE_AWAKE;
	}
	if (s->sleep_ms == 0u || (uint32_t)(now_ms - s->last_motion_ms) < s->sleep_ms) {
		return METER_IDLE_AWAKE;
	}
	return prov_busy ? METER_IDLE_HELD : METER_IDLE_SLEEP;
}

bool meter_idle_toggle(bool crank_mode, uint16_t *power_w, uint8_t *cadence_rpm,
		       struct meter_ride *ride)
{
	if (meter_idle_moving(crank_mode, *power_w, *cadence_rpm)) {
		ride->power_w = *power_w;
		ride->cadence_rpm = *cadence_rpm;
		*power_w = 0u;
		*cadence_rpm = 0u;
		return false;
	}
	if (!meter_idle_moving(crank_mode, ride->power_w, ride->cadence_rpm)) {
		/* Nothing worth resuming (never moved, or remembered in TIME
		 * mode with no cadence and now in CRANK): the boot rider. */
		ride->power_w = METER_IDLE_DEFAULT_POWER_W;
		ride->cadence_rpm = METER_IDLE_DEFAULT_CADENCE_RPM;
	}
	*power_w = ride->power_w;
	*cadence_rpm = ride->cadence_rpm;
	return true;
}
