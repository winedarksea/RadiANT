/* SPDX-License-Identifier: Apache-2.0 */
/*
 * trainer_erg.h - hold a target power (ERG) with a brake: from the target and
 * what the trainer measures, the brake force.
 *
 * A real driver (apps/smart_trainer/src/trainer_source.h) can use this as it
 * is; the simulated rider in trainer_model.c does. No kernel, no clock, no
 * floating point, no 64-bit division.
 *
 * IT SETS A FORCE, NEVER A POWER. The rider makes the power. What the trainer
 * reports is what it measured, and that is near the target, not equal to it.
 *
 * What a step does:
 *   - force = target / speed, with the speed smoothed, so the brake does not
 *     chase each pedal stroke;
 *   - a slow correction from the measured power, for a brake that gives a
 *     little more or less than it was asked for;
 *   - below the low speed or the low cadence, LESS force, down to none at a
 *     standstill, and `speed_low` set. target / speed alone rises as the rider
 *     slows, slows them more, and stalls them;
 *   - the force rises slowly and falls fast, so a sudden target, or a start,
 *     builds up over a few seconds.
 *
 * TESTED IN SIMULATION ONLY. Every default below is a starting value: a real
 * flywheel, brake and power measurement need their own, found with a rider.
 */

#ifndef TRAINER_ERG_H_
#define TRAINER_ERG_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct trainer_erg_cfg {
	uint32_t max_force_mn;   /* the most the brake can give, up to 2000 N */
	uint32_t rise_mn_s;      /* the force's fastest rise, up to 1000 N/s */
	uint32_t fall_mn_s;      /* and fall */
	uint16_t low_speed_mm_s; /* not 0; at least 500 */
	uint8_t  low_cadence_rpm; /* not 0 */
};

/* Starting values. Speeds and forces are at the wheel: a trainer that brakes
 * a faster flywheel passes the wheel's equivalents, or its own limits. */
#define TRAINER_ERG_RISE_MN_S       6000u  /* 100 W more at 30 km/h: 2 s */
#define TRAINER_ERG_FALL_MN_S       20000u
#define TRAINER_ERG_LOW_SPEED_MM_S  2000u  /* 7 km/h */
#define TRAINER_ERG_LOW_CADENCE_RPM 50u

/* The largest correction from the measured power. */
#define TRAINER_ERG_TRIM_MAX_PERCENT 10

struct trainer_erg {
	uint32_t force_mn;    /* the last step's answer */
	uint32_t speed_mm_s;  /* smoothed */
	int32_t  trim;        /* correction, 1 = 2^-20 */
	bool     speed_low;   /* trainer_report.erg_speed_low */
};

/* When ERG begins: the force the brake is at, and the speed. The change to the
 * target is then gradual. */
void trainer_erg_start(struct trainer_erg *e, uint32_t force_mn, uint32_t speed_mm_s);

/* A few times a second or faster, with the time since the last step. Returns
 * the force to set, mN. `cadence_rpm` or `power_w` is -1 if it is not measured;
 * without a power there is no correction. A new target needs no other call. */
uint32_t trainer_erg_step(struct trainer_erg *e, const struct trainer_erg_cfg *cfg,
			  uint16_t target_w, uint32_t speed_mm_s, int32_t cadence_rpm,
			  int32_t power_w, uint32_t dt_ms);

#ifdef __cplusplus
}
#endif

#endif /* TRAINER_ERG_H_ */
