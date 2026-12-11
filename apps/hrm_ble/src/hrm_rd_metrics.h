/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * A running-dynamics reading (src/rd_sensor.h, physical units) to the RD
 * profile's wire scale, and the step-count integrator. Kernel-free, so
 * apps/hrm_ble/tests/rd_metrics compiles it unmodified on native_sim.
 */

#ifndef HRM_RD_METRICS_H_
#define HRM_RD_METRICS_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_profile_rd.h>

#include "rd_sensor.h"

/* With no leader speed and no step length from the source: a nominal metre,
 * so vertical ratio still has a denominator. */
#define HRM_RD_NOMINAL_STEP_MM 1000u

/*
 * Fill `m` from `r`, every field but step_count (the profile's
 * accumulator). `speed_256` is the session leader's page 0x10 speed in
 * 1/256 m/s, or RADIANT_PROFILE_RD_SPEED_INVALID.
 *
 * Cadence is strides/min (6.4.1) and a stride is two steps, so the step
 * rate is 2 * cadence / 60 per second and, where the source left them 0,
 *   step length   = speed / step rate          (HRM_RD_NOMINAL_STEP_MM
 *                                               without a speed)
 *   vertical ratio = vertical oscillation / step length.
 * Values beyond a field's width are clamped to its maximum; percentages to
 * 100 %.
 */
void hrm_rd_metrics_from_reading(const struct rd_sensor_reading *r, uint16_t speed_256,
				 struct radiant_profile_rd_metrics *m);

/* Steps from cadence over time: 2 * cadence steps a minute, with the
 * fraction carried between calls. */
struct hrm_rd_steps {
	uint64_t acc;      /* steps * 100 * 60000 not yet whole */
	uint32_t last_ms;
	bool     started;
};

/* The whole steps since the last call at `now_ms` (the first call only
 * starts the clock and returns 0). */
uint32_t hrm_rd_steps_advance(struct hrm_rd_steps *s, uint16_t cadence_x100, uint32_t now_ms);

#endif /* HRM_RD_METRICS_H_ */
