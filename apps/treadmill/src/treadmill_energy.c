/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * treadmill_energy.c - see treadmill_energy.h. Integer only, kernel-free.
 *
 * THE MODELS. Each is transcribed from its paper; the float reference, the
 * full citations and the page and equation numbers are in
 * tools/gen_treadmill_energy.py, which also generates the tables this file
 * interpolates. Rates are W/kg in the papers and mW/kg here.
 *
 *   Walking   LCDA graded walking (Looney et al. 2019, MSSE 51(9), Eq. 2 and
 *             Table 2), G in percent:
 *               1.44 + 1.94 S^0.43 + 0.24 S^4
 *                    + 0.34 S G (1 - 1.05^(1 - 1.1^(G + 32)))
 *   Walking,  Height-Weight-Speed (Weyand et al. 2013, JAP 115, Eq. 2) for
 *   height    the level part, at 20.1 J/ml O2:
 *   known       2.0 x resting + 5.6 V^2/Ht (ml O2/kg/min)
 *             plus LCDA's grade term, which is zero on the flat - so on the
 *             flat this is HWS exactly, up to 1.6 m/s. HWS's protocol
 *             stopped at 1.9 m/s and its quadratic falls far below LCDA
 *             above that (a ~36 % step at the walk-run switch), so the level
 *             part blends linearly into LCDA's from 1.6 to 1.9 m/s. The
 *             composite and the blend are this project's. Heights outside
 *             1.0-2.5 m count as unknown. Note HWS starts at 2 x resting the
 *             moment the belt moves, against 1.4 x (standing) when it is
 *             stopped: the model's minimum walking cost, not a defect.
 *   Running   RE3 graded running (Looney, Hoogkamer & Kram 2025, EJAP, Eq. 4
 *             with the erratum's "+ 43"), G as a decimal:
 *               4.43 + 1.51 S + 0.37 S^2
 *                    + 30.43 S G (1 - 1.133^(1 - 1.056^(100 G + 43)))
 *   Resting   Mifflin-St Jeor (1990) when height, age and sex are all known;
 *             otherwise 1.44 / 1.4 W/kg.
 *
 * STANDING VS RESTING. LCDA's 1.44 W/kg is a STANDING rate, and RE3's paper
 * treats the same 1.44 as the standing rate inside its gross figure. A
 * resting (Mifflin, seated/supine) rate is lower: Ludlow & Weyand 2017
 * report the walking literature's standing rates at 1.4x supine rest. So
 * with a full profile the model's 1.44 x mass is swapped for 1.4 x the
 * person's resting rate, and without one the default resting rate is
 * 1.44 / 1.4 = 1.03 W/kg (that paper measured 1.05 W/kg supine). Net is
 * gross minus RESTING, never minus standing.
 *
 * DIVISIONS. Each term is mW/kg; whole-body mW is that x mass_10g / 100.
 * The largest product is 6500^2 x 370 = 1.6e10 (RE3's S^2 term) before its
 * divide, and gross per kg stays under 2e5 mW/kg at the clamps, x 65535 for
 * the mass - all well inside int64.
 */

#include <stddef.h>
#include <stdint.h>

#include "treadmill_energy.h"
#include "treadmill_energy_tables.h"

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

static int32_t interp_u16(const uint16_t *t, uint32_t n, uint32_t x, uint32_t step)
{
	uint32_t i = x / step;

	if (i >= n - 1u) {
		return (int32_t)t[n - 1u];
	}
	return (int32_t)t[i] +
	       (((int32_t)t[i + 1u] - (int32_t)t[i]) * (int32_t)(x - i * step)) / (int32_t)step;
}

static int32_t interp_s16(const int16_t *t, uint32_t n, uint32_t x, uint32_t step)
{
	uint32_t i = x / step;

	if (i >= n - 1u) {
		return (int32_t)t[n - 1u];
	}
	return (int32_t)t[i] + (((int32_t)t[i + 1u] - (int32_t)t[i]) * (int32_t)(x - i * step)) /
				       (int32_t)step;
}

static int32_t clamp_s32(int32_t x, int32_t lo, int32_t hi)
{
	return (x < lo) ? lo : (x > hi) ? hi : x;
}

static uint32_t min_u32(uint32_t a, uint32_t b)
{
	return (a < b) ? a : b;
}

void treadmill_energy_init(struct treadmill_energy_ctx *c, uint32_t run_above_mm_s,
			   uint32_t walk_below_mm_s)
{
	if (c == NULL) {
		return;
	}
	if (run_above_mm_s == 0u) {
		run_above_mm_s = TREADMILL_ENERGY_RUN_ABOVE_DEFAULT;
	}
	if (walk_below_mm_s == 0u) {
		walk_below_mm_s = TREADMILL_ENERGY_WALK_BELOW_DEFAULT;
	}
	if (walk_below_mm_s > run_above_mm_s) {
		uint32_t t = walk_below_mm_s;

		walk_below_mm_s = run_above_mm_s;
		run_above_mm_s = t;
	}
	c->run_above_mm_s = run_above_mm_s;
	c->walk_below_mm_s = walk_below_mm_s;
	c->gait = TREADMILL_GAIT_WALK;
}

uint32_t treadmill_energy_mifflin_mw(const struct treadmill_energy_profile *p)
{
	int64_t mkcal_day;
	uint32_t mass_10g;

	int64_t floor_mkcal_day;

	if (p == NULL || p->height_mm == 0u || p->age_y == 0u || p->age_y > TE_AGE_MAX_Y ||
	    (p->sex != TREADMILL_SEX_MALE && p->sex != TREADMILL_SEX_FEMALE)) {
		return 0u;
	}
	mass_10g = (p->mass_10g != 0u) ? p->mass_10g : TREADMILL_DEFAULT_MASS_10G;
	/* kcal/day = 10 W(kg) + 6.25 H(cm) - 5 A + (5 | -161), in milli-kcal:
	 * 10 x mass_10g / 100 kcal = 100 x mass_10g mkcal; 6.25 x height_mm / 10
	 * kcal = 625 x height_mm mkcal. */
	mkcal_day = 100 * (int64_t)mass_10g + 625 * (int64_t)p->height_mm -
		    5000 * (int64_t)p->age_y + ((p->sex == TREADMILL_SEX_MALE) ? 5000 : -161000);
	/* Floor: half the default resting rate for this mass, so an extreme
	 * profile (very light, very short, very old) cannot report a resting
	 * rate near zero. mW/kg x kg -> mkcal/day = mW x 86400 / 4184. */
	floor_mkcal_day = ((int64_t)mass_10g * TE_REST_DEFAULT_MW_KG / 100) *
			  TE_REST_FLOOR_X1000 / 1000 * 86400 / 4184;
	if (mkcal_day < floor_mkcal_day) {
		mkcal_day = floor_mkcal_day;
	}
	if (mkcal_day <= 0) {
		return 0u;
	}
	/* mW = kcal/day x 4184 J / 86400 s x 1000 mW/W = mkcal/day x 4184 / 86400 */
	return (uint32_t)((mkcal_day * 4184) / 86400);
}

static uint8_t pick_gait(struct treadmill_energy_ctx *c, const struct treadmill_energy_in *in)
{
	if (in->gait_hint == TREADMILL_GAIT_WALK || in->gait_hint == TREADMILL_GAIT_RUN) {
		/* An override also moves the hysteresis, so releasing it to AUTO
		 * continues from where the source left the gait. */
		c->gait = in->gait_hint;
	} else if (c->gait == TREADMILL_GAIT_RUN) {
		if (in->speed_mm_s < c->walk_below_mm_s) {
			c->gait = TREADMILL_GAIT_WALK;
		}
	} else if (in->speed_mm_s >= c->run_above_mm_s) {
		c->gait = TREADMILL_GAIT_RUN;
	} else {
		c->gait = TREADMILL_GAIT_WALK;
	}
	return c->gait;
}

void treadmill_energy_eval(struct treadmill_energy_ctx *c,
			   const struct treadmill_energy_profile *p,
			   const struct treadmill_energy_in *in,
			   struct treadmill_energy_out *out)
{
	static const struct treadmill_energy_profile none;
	struct treadmill_energy_profile clean;
	uint32_t mass_10g;
	uint32_t bmr_mw;
	int64_t resting_mw;
	int64_t standing_mw;
	int64_t gross_mw;
	uint8_t gait;

	if (c == NULL || in == NULL || out == NULL) {
		return;
	}
	if (p == NULL) {
		p = &none;
	}
	if (p->height_mm != 0u &&
	    (p->height_mm < TE_HEIGHT_MIN_MM || p->height_mm > TE_HEIGHT_MAX_MM)) {
		/* A height no adult has is a bad report, not a person: drop it
		 * (a 1 mm height would put megawatts through HWS's V^2/Ht). */
		clean = *p;
		clean.height_mm = 0u;
		p = &clean;
	}
	mass_10g = (p->mass_10g != 0u) ? p->mass_10g : TREADMILL_DEFAULT_MASS_10G;
	bmr_mw = treadmill_energy_mifflin_mw(p);
	if (bmr_mw != 0u) {
		resting_mw = bmr_mw;
		standing_mw = ((int64_t)bmr_mw * TE_STAND_PER_REST_X1000) / 1000;
	} else {
		resting_mw = ((int64_t)mass_10g * TE_REST_DEFAULT_MW_KG) / 100;
		standing_mw = ((int64_t)mass_10g * TE_STAND_MW_KG) / 100;
	}

	gait = pick_gait(c, in);

	if (in->speed_mm_s == 0u) {
		/* A stopped belt is somebody standing on it (or nobody: the
		 * caller's gating decides that), in either gait. */
		gross_mw = standing_mw;
	} else if (gait == TREADMILL_GAIT_WALK) {
		uint32_t v = min_u32(in->speed_mm_s, TE_WALK_SPEED_MAX_MM_S);
		int32_t g = clamp_s32(in->grade_centi_pct, TE_WALK_GRADE_MIN_CENTI,
				      TE_WALK_GRADE_MAX_CENTI);
		int64_t grade_mw_kg =
			((int64_t)interp_s16(te_walk_grade_mw_kg_per_m_s,
					     ARRAY_LEN(te_walk_grade_mw_kg_per_m_s),
					     (uint32_t)(g - TE_WALK_GRADE_MIN_CENTI),
					     TE_GRADE_STEP_CENTI) *
			 v) / 1000;

		int64_t lcda_mw = standing_mw +
				  (((int64_t)interp_u16(te_walk_level_mw_kg,
							ARRAY_LEN(te_walk_level_mw_kg), v,
							TE_WALK_SPEED_STEP_MM_S) -
				    TE_STAND_MW_KG) *
				   mass_10g) / 100;
		int64_t level_mw = lcda_mw;

		if (p->height_mm != 0u && v < TE_HWS_BLEND_TO_MM_S) {
			/* HWS: 2 x resting + 5.6 V^2/Ht, blended into LCDA's
			 * level term over the top of its speed range. */
			int64_t hws_mw = TE_HWS_REST_MULT * resting_mw +
					 ((((int64_t)TE_HWS_NUM * v * v) /
					   ((int64_t)TE_HWS_DEN * p->height_mm)) *
					  mass_10g) / 100;

			if (v <= TE_HWS_BLEND_FROM_MM_S) {
				level_mw = hws_mw;
			} else {
				level_mw = hws_mw + ((lcda_mw - hws_mw) *
						     (int64_t)(v - TE_HWS_BLEND_FROM_MM_S)) /
							    (TE_HWS_BLEND_TO_MM_S -
							     TE_HWS_BLEND_FROM_MM_S);
			}
		}
		gross_mw = level_mw + (grade_mw_kg * mass_10g) / 100;
	} else {
		uint32_t v = min_u32(in->speed_mm_s, TE_RUN_SPEED_MAX_MM_S);
		int32_t g = clamp_s32(in->grade_centi_pct, TE_RUN_GRADE_MIN_CENTI,
				      TE_RUN_GRADE_MAX_CENTI);
		/* 4.43 + 1.51 S + 0.37 S^2 with S = v / 1000 */
		int64_t level_mw_kg = TE_RE3_C0 + ((int64_t)TE_RE3_C1 * v) / 1000 +
				      ((int64_t)TE_RE3_C2 * v * v) / 1000000;
		int64_t grade_mw_kg =
			((int64_t)interp_s16(te_run_grade_mw_kg_per_m_s,
					     ARRAY_LEN(te_run_grade_mw_kg_per_m_s),
					     (uint32_t)(g - TE_RUN_GRADE_MIN_CENTI),
					     TE_GRADE_STEP_CENTI) *
			 v) / 1000;

		gross_mw = standing_mw +
			   ((level_mw_kg - TE_STAND_MW_KG + grade_mw_kg) * mass_10g) / 100;
	}

	/* Never below rest: a steep enough descent is cheap, not negative. */
	if (gross_mw < resting_mw) {
		gross_mw = resting_mw;
	}
	if (gross_mw > (int64_t)UINT32_MAX) {
		gross_mw = (int64_t)UINT32_MAX;
	}
	out->gross_mw = (uint32_t)gross_mw;
	out->resting_mw = (uint32_t)resting_mw;
	out->gait = gait;
}
