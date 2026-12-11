/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * See hrm_rd_metrics.h.
 */

#include <string.h>

#include "hrm_rd_metrics.h"

static uint16_t clamp16(uint32_t v, uint32_t max)
{
	return (uint16_t)((v > max) ? max : v);
}

void hrm_rd_metrics_from_reading(const struct rd_sensor_reading *r, uint16_t speed_256,
				 struct radiant_profile_rd_metrics *m)
{
	uint32_t step_mm;

	memset(m, 0, sizeof(*m));

	m->cadence_32 = clamp16((uint32_t)r->cadence_x100 * RADIANT_PROFILE_RD_CADENCE_PER_STRIDE_MIN /
				100u, RADIANT_PROFILE_RD_CADENCE_MAX);
	m->gct_ms = clamp16(r->gct_ms, RADIANT_PROFILE_RD_GCT_MAX);
	m->vert_osc_quarter_mm = clamp16((uint32_t)r->vert_osc_x10_mm *
					 RADIANT_PROFILE_RD_VERT_OSC_PER_MM / 10u,
					 RADIANT_PROFILE_RD_VERT_OSC_MAX);
	m->stance_quarter = clamp16((uint32_t)r->stance_x100 * RADIANT_PROFILE_RD_STANCE_PER_PERCENT /
				    100u, 100u * RADIANT_PROFILE_RD_STANCE_PER_PERCENT);
	m->balance_32 = clamp16((uint32_t)r->balance_x100 * RADIANT_PROFILE_RD_BALANCE_PER_PERCENT /
				100u, 100u * RADIANT_PROFILE_RD_BALANCE_PER_PERCENT);
	m->walking = r->walking;

	step_mm = r->step_length_mm;
	if (step_mm == 0u && r->cadence_x100 != 0u) {
		if (speed_256 != RADIANT_PROFILE_RD_SPEED_INVALID) {
			/* mm = (speed_256 / 256) * 1000 / (2 * (cadence_x100 / 100) / 60)
			 *    = speed_256 * 6 000 000 / (512 * cadence_x100) */
			step_mm = (uint32_t)((uint64_t)speed_256 * 6000000ull /
					     (512ull * r->cadence_x100));
		} else {
			step_mm = HRM_RD_NOMINAL_STEP_MM;
		}
	}
	m->step_length_mm = clamp16(step_mm, RADIANT_PROFILE_RD_STEP_LEN_MAX);

	if (r->vert_ratio_x100 != 0u) {
		m->vert_ratio_32 = clamp16((uint32_t)r->vert_ratio_x100 *
					   RADIANT_PROFILE_RD_VERT_RATIO_PER_PERCENT / 100u,
					   100u * RADIANT_PROFILE_RD_VERT_RATIO_PER_PERCENT);
	} else if (m->step_length_mm != 0u) {
		/* % = (vo_x10 / 10) / step_mm * 100, then * 32 for the wire. */
		m->vert_ratio_32 = clamp16((uint32_t)r->vert_osc_x10_mm * 10u *
					   RADIANT_PROFILE_RD_VERT_RATIO_PER_PERCENT /
					   m->step_length_mm,
					   100u * RADIANT_PROFILE_RD_VERT_RATIO_PER_PERCENT);
	}
}

uint32_t hrm_rd_steps_advance(struct hrm_rd_steps *s, uint16_t cadence_x100, uint32_t now_ms)
{
	const uint64_t per_step = 100ull * 60000ull;
	uint32_t whole = 0u;

	if (s->started) {
		/* Unsigned difference: a wrapping millisecond clock is fine. */
		s->acc += 2ull * cadence_x100 * (uint32_t)(now_ms - s->last_ms);
		whole = (uint32_t)(s->acc / per_step);
		s->acc -= (uint64_t)whole * per_step;
	}
	s->started = true;
	s->last_ms = now_ms;
	return whole;
}
