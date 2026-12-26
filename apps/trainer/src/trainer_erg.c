/* SPDX-License-Identifier: Apache-2.0 */
/*
 * trainer_erg.c - see trainer_erg.h. No Zephyr header, on purpose.
 */

#include <stdbool.h>
#include <stdint.h>

#include "trainer_erg.h"

/* Time constants, ms. */
#define SMOOTH_MS 500
#define TRIM_MS   15000

#define TRIM_ONE (1 << 20)
#define TRIM_MAX (TRIM_ONE / 100 * TRAINER_ERG_TRIM_MAX_PERCENT)

/* A late step is not a licence for one large one; also what keeps the products
 * below in 32 bits. */
#define STEP_MAX_MS 1000u

/* target x 10^6 (W to mN x mm/s) must fit in 32 bits. */
#define TARGET_MAX_W 4000u

void trainer_erg_start(struct trainer_erg *e, uint32_t force_mn, uint32_t speed_mm_s)
{
	e->force_mn = force_mn;
	e->speed_mm_s = speed_mm_s;
	e->trim = 0;
	e->speed_low = false;
}

uint32_t trainer_erg_step(struct trainer_erg *e, const struct trainer_erg_cfg *cfg,
			  uint16_t target_w, uint32_t speed_mm_s, int32_t cadence_rpm,
			  int32_t power_w, uint32_t dt_ms)
{
	uint32_t dt = (dt_ms > STEP_MAX_MS) ? STEP_MAX_MS : dt_ms;
	uint32_t target = (target_w > TARGET_MAX_W) ? TARGET_MAX_W : target_w;
	uint32_t ease = 1024u; /* the share of the force a slow rider gets */
	uint32_t want;
	uint32_t step;

	e->speed_mm_s = (uint32_t)((int32_t)e->speed_mm_s +
				   ((int32_t)speed_mm_s - (int32_t)e->speed_mm_s) * (int32_t)dt /
					   (int32_t)(SMOOTH_MS + dt));

	if (speed_mm_s < cfg->low_speed_mm_s) {
		ease = speed_mm_s * 1024u / cfg->low_speed_mm_s;
	}
	if (cadence_rpm >= 0 && cadence_rpm < cfg->low_cadence_rpm) {
		uint32_t c = (uint32_t)cadence_rpm * 1024u / cfg->low_cadence_rpm;

		ease = (c < ease) ? c : ease;
	}
	e->speed_low = (ease < 1024u);

	want = target * 1000000u /
	       ((e->speed_mm_s > cfg->low_speed_mm_s) ? e->speed_mm_s : cfg->low_speed_mm_s);
	want = (uint32_t)(((uint64_t)want * (uint32_t)(TRIM_ONE + e->trim)) >> 20);
	/* Squared: target / speed rises as much as the first one takes off. */
	want = (uint32_t)(((uint64_t)want * (ease * ease)) >> 20);
	if (want > cfg->max_force_mn) {
		want = cfg->max_force_mn;
	}

	if (want > e->force_mn) {
		step = cfg->rise_mn_s * dt / 1000u;
		if (want - e->force_mn > step) {
			e->force_mn += step;
			return e->force_mn;
		}
	} else {
		step = cfg->fall_mn_s * dt / 1000u;
		if (e->force_mn - want > step) {
			e->force_mn -= step;
			return e->force_mn;
		}
	}
	e->force_mn = want;

	/* The brake is where it was asked to be and the rider is up to speed:
	 * what still differs is the brake's own error. */
	if (power_w >= 0 && target > 0u && want < cfg->max_force_mn && !e->speed_low) {
		int32_t err = (int32_t)target - power_w;
		int32_t lim = (int32_t)target / 4;

		err = (err > lim) ? lim : (err < -lim) ? -lim : err;
		e->trim += err * (TRIM_ONE / TRIM_MS) * (int32_t)dt / (int32_t)target;
		e->trim = (e->trim > TRIM_MAX)	  ? TRIM_MAX
			  : (e->trim < -TRIM_MAX) ? -TRIM_MAX
						  : e->trim;
	}
	return e->force_mn;
}
