/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * treadmill_energy.h - the calorie ESTIMATE: metabolic power from belt speed,
 * grade and what is known about the person on the belt.
 *
 * It is an estimate and nothing here pretends otherwise. The best published
 * equations still miss an individual by roughly 5-12 % on a treadmill, and by
 * more for anyone unlike the people they were fitted on. The models and their
 * papers are in treadmill_energy.c and tools/gen_treadmill_energy.py.
 *
 * NO ZEPHYR HEADER, NO FLOAT, NO CLOCK - like treadmill_state.c, so it can be
 * lifted onto a console MCU as it is, and so apps/treadmill/tests/energy can
 * drive it on native_sim.
 */
#ifndef TREADMILL_ENERGY_H_
#define TREADMILL_ENERGY_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Gait. AUTO (as a hint) means "pick by speed"; the result is WALK or RUN. */
#define TREADMILL_GAIT_AUTO 0u
#define TREADMILL_GAIT_WALK 1u
#define TREADMILL_GAIT_RUN  2u

#define TREADMILL_SEX_UNKNOWN 0u
#define TREADMILL_SEX_MALE    1u
#define TREADMILL_SEX_FEMALE  2u

/* Defaults for the walk-run switch, mm/s: the hysteresis band brackets the
 * ~2.0 m/s where people change gait, and the top of LCDA's data (1.96 m/s). */
#define TREADMILL_ENERGY_RUN_ABOVE_DEFAULT  2100u
#define TREADMILL_ENERGY_WALK_BELOW_DEFAULT 1900u

/* 75.00 kg. A number has to be picked for the calorie estimate and an
 * unsupplied mass is the common case; picking one and naming it is better than
 * reporting no calories at all. */
#define TREADMILL_DEFAULT_MASS_10G 7500u

/* What is known about the person. 0 in any field means "not known". */
struct treadmill_energy_profile {
	uint16_t mass_10g;  /* 0.01 kg */
	uint16_t height_mm;
	uint8_t  age_y;
	uint8_t  sex;       /* TREADMILL_SEX_* */
};

struct treadmill_energy_in {
	uint32_t speed_mm_s;
	int32_t  grade_centi_pct;
	uint8_t  gait_hint; /* TREADMILL_GAIT_*; AUTO picks by speed */
};

struct treadmill_energy_out {
	uint32_t gross_mw;   /* whole-body metabolic power, standing included */
	uint32_t resting_mw; /* the resting rate inside it; net = gross - resting */
	uint8_t  gait;       /* TREADMILL_GAIT_WALK or _RUN, as evaluated */
};

/* The estimator's memory: only the gait, for the hysteresis. */
struct treadmill_energy_ctx {
	uint32_t run_above_mm_s;
	uint32_t walk_below_mm_s;
	uint8_t  gait;
};

/* Zeroed thresholds take the defaults above. walk_below > run_above is
 * swapped rather than refused: a band, either way round. Starts walking. */
void treadmill_energy_init(struct treadmill_energy_ctx *c, uint32_t run_above_mm_s,
			   uint32_t walk_below_mm_s);

/* One evaluation. Updates the gait hysteresis in `c`; reads nothing else.
 * An unknown mass uses TREADMILL_DEFAULT_MASS_10G (75.00 kg). */
void treadmill_energy_eval(struct treadmill_energy_ctx *c,
			   const struct treadmill_energy_profile *p,
			   const struct treadmill_energy_in *in,
			   struct treadmill_energy_out *out);

/* Mifflin-St Jeor resting rate, mW, or 0 if height, age or sex is unknown
 * (or the inputs give a figure <= 0). An unknown mass takes the default, as
 * everywhere else. Exposed for tests. */
uint32_t treadmill_energy_mifflin_mw(const struct treadmill_energy_profile *p);

#ifdef __cplusplus
}
#endif

#endif /* TREADMILL_ENERGY_H_ */
