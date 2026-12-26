/* SPDX-License-Identifier: Apache-2.0 */
/*
 * trainer_model.c - see trainer_model.h. No Zephyr header, on purpose: the
 * include list is the check that tests/model can compile this on its own.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_profile_fec.h>
#include <radiant/radiant_profile_fec_tx.h>
#include "trainer_model.h"

#define G_MS2 9.81f

/* The simulated rider and machine in ERG. Plausible, not measured. */
#define RIDE_MASS_KG       40u     /* what the flywheel feels like */
#define RIDE_TURN_N_M      816u    /* most work in one crank turn, N x m (130 Nm) */
#define RIDE_CATCH_UP_MM_S 900     /* the cadence error they push hardest at */
#define RIDE_GEAR_MM       5500u   /* 50/19 on a 2.1 m wheel */
#define RIDE_GEAR_MIN_MM   2500u
#define RIDE_GEAR_MAX_MM   8000u

/* Wander per tick, and how much of it is pulled back: effort about 2 % over
 * some 4 s, cadence about 1 % over some 8 s. 1/16 per mille. */
#define EFFORT_STEP   (12 * 16)
#define EFFORT_DECAY  16
#define CADENCE_STEP  (3 * 16)
#define CADENCE_DECAY 32

static const struct trainer_erg_cfg erg_cfg = {
	.max_force_mn = TRAINER_MAX_RESISTANCE_N * 1000u,
	.rise_mn_s = TRAINER_ERG_RISE_MN_S,
	.fall_mn_s = TRAINER_ERG_FALL_MN_S,
	.low_speed_mm_s = TRAINER_ERG_LOW_SPEED_MM_S,
	.low_cadence_rpm = TRAINER_ERG_LOW_CADENCE_RPM,
};

void trainer_model_init(struct trainer_model *m)
{
	memset(m, 0, sizeof(*m));
	m->rider_power_w = TRAINER_DEFAULT_RIDER_POWER_W;
	m->cadence_rpm = TRAINER_DEFAULT_RIDER_CADENCE_RPM;
	m->mode = TRAINER_MODE_SIM;
	m->wind_coeff_centi = TRAINER_DEFAULT_WIND_COEFF_CENTI;
	m->wind_speed_kph = 0;
	m->drafting_centi = TRAINER_DEFAULT_DRAFTING_CENTI;
	m->grade_centi_pct = 0;
	m->crr_5e5 = TRAINER_DEFAULT_CRR_5E5;
	m->user_weight_10g = TRAINER_DEFAULT_USER_WEIGHT_10G;
	m->bike_weight_50g = TRAINER_DEFAULT_BIKE_WEIGHT_50G;
	m->wheel_diameter_cm = TRAINER_DEFAULT_WHEEL_DIAM_CM;
	trainer_model_vary(m, TRAINER_DEFAULT_RIDER_SEED);
}

void trainer_model_vary(struct trainer_model *m, uint32_t seed)
{
	m->seed = seed;
	m->effort_wander = 0;
	m->cadence_wander = 0;
}

void trainer_model_set_rider(struct trainer_model *m, uint16_t power_w,
			     uint8_t cadence_rpm)
{
	m->rider_power_w = power_w;
	m->cadence_rpm = cadence_rpm;
}

void trainer_model_basic_resistance(struct trainer_model *m,
				    uint8_t resistance_half_pct)
{
	m->mode = TRAINER_MODE_BASIC;
	/* 200 half-percent is 100 %; anything above is not a resistance. */
	m->resistance_half_pct = (resistance_half_pct > 200u)
					 ? 200u
					 : resistance_half_pct;
}

void trainer_model_target_power(struct trainer_model *m,
				uint16_t power_quarter_w)
{
	if (m->mode != TRAINER_MODE_ERG) {
		uint32_t gear = RIDE_GEAR_MM;

		/* The brake starts from the force there is, and the rider from
		 * their speed, in the gear that gives them their cadence. */
		m->push_mn = (uint32_t)(m->resistance_n * 1000.0f);
		trainer_erg_start(&m->erg, m->push_mn, m->speed_mm_s);
		if (m->crank_rpm != 0u) {
			gear = m->speed_mm_s * 60u / m->crank_rpm;
			gear = (gear < RIDE_GEAR_MIN_MM)   ? RIDE_GEAR_MIN_MM
			       : (gear > RIDE_GEAR_MAX_MM) ? RIDE_GEAR_MAX_MM
							   : gear;
		}
		m->gear_mm = (uint16_t)gear;
	}
	m->mode = TRAINER_MODE_ERG;
	m->target_power_qw = power_quarter_w;
}

void trainer_model_wind(struct trainer_model *m,
			const struct radiant_profile_fec_cmd_wind_resistance *w)
{
	m->mode = TRAINER_MODE_SIM;
	m->wind_coeff_centi = w->coefficient_valid
				      ? w->coefficient_centi
				      : TRAINER_DEFAULT_WIND_COEFF_CENTI;
	m->wind_speed_kph = w->wind_speed_valid ? w->wind_speed_kph : 0;
	m->drafting_centi = w->drafting_valid ? w->drafting_centi
					      : TRAINER_DEFAULT_DRAFTING_CENTI;
}

void trainer_model_track(struct trainer_model *m,
			 const struct radiant_profile_fec_cmd_track_resistance *t)
{
	m->mode = TRAINER_MODE_SIM;
	/* The decoder already turned the 0xFFFF sentinel into 0: SS8.8.4.1
	 * says an FE told nothing assumes flat ground. */
	m->grade_centi_pct = t->grade_centi_pct;
	m->crr_5e5 = t->rolling_resistance_valid ? t->rolling_resistance
						 : TRAINER_DEFAULT_CRR_5E5;
}

void trainer_model_user(struct trainer_model *m,
			const struct radiant_profile_fec_cmd_user_config *u)
{
	m->user_weight_10g = u->user_weight_valid
				     ? u->user_weight_10g
				     : TRAINER_DEFAULT_USER_WEIGHT_10G;
	m->bike_weight_50g = u->bike_weight_valid
				     ? u->bike_weight_50g
				     : TRAINER_DEFAULT_BIKE_WEIGHT_50G;
	m->wheel_diameter_cm = u->wheel_diameter_valid
				       ? u->wheel_diameter_cm
				       : TRAINER_DEFAULT_WHEEL_DIAM_CM;
}

static float total_mass_kg(const struct trainer_model *m)
{
	return (float)m->user_weight_10g * 0.01f +
	       (float)m->bike_weight_50g * 0.05f;
}

float trainer_model_resistance_n(const struct trainer_model *m, float speed_ms)
{
	float mass = total_mass_kg(m);
	float grade = 0.0f;
	float rel;
	float total;

	/* BASIC is a flat road plus the brake; the grade is the simulation's
	 * and does not apply to it. */
	if (m->mode != TRAINER_MODE_BASIC) {
		grade = (float)m->grade_centi_pct / 10000.0f;
	}

	/* Equation 8-13, gravitational. Negative downhill. */
	total = mass * G_MS2 * grade;
	/* Equation 8-14, rolling. */
	total += mass * G_MS2 * ((float)m->crr_5e5 * 5e-5f);
	/* Equation 8-15, wind. Signed: a tailwind faster than the rider
	 * pushes, which is the one way this term goes negative. */
	rel = speed_ms + (float)m->wind_speed_kph / 3.6f;
	total += 0.5f * ((float)m->wind_coeff_centi * 0.01f) * rel *
		 (rel < 0.0f ? -rel : rel) * ((float)m->drafting_centi * 0.01f);

	if (m->mode == TRAINER_MODE_BASIC) {
		total += (float)TRAINER_MAX_RESISTANCE_N *
			 ((float)m->resistance_half_pct / 200.0f);
	}

	/* A brake cannot push the rider downhill. */
	return (total < 0.0f) ? 0.0f : total;
}

float trainer_model_solve_speed(const struct trainer_model *m, float power_w)
{
	float lo = 0.0f;
	float hi = TRAINER_SPEED_MAX_MS;

	if (power_w <= 0.0f) {
		return 0.0f;
	}
	if (trainer_model_resistance_n(m, hi) * hi < power_w) {
		return hi;
	}

	/* resistance(v) x v rises with v wherever it is positive, which is
	 * what bisection needs; where the clamp holds it at 0 (a steep
	 * descent), the crossing is simply further up. */
	for (uint32_t i = 0; i < TRAINER_SOLVE_ITERATIONS; i++) {
		float mid = 0.5f * (lo + hi);

		if (trainer_model_resistance_n(m, mid) * mid < power_w) {
			lo = mid;
		} else {
			hi = mid;
		}
	}
	return hi;
}

#if defined(TRAINER_MODEL_INTEGER)
/*
 * trainer_model_resistance_n() and trainer_model_solve_speed() in integers, for
 * a chip without an FPU: the two must say the same, and tests/model's
 * trainer.model.integer compares them.
 *
 * The force unit is 1 N / 6.48e12, in which every coefficient is a whole
 * number and the wind's is 1. The speed unit is 0.5 mm/s.
 */
static uint64_t resistance_units(const struct trainer_model *m, int64_t still,
				 uint32_t half_mm_s)
{
	/* m/s x 18000: 1 km/h is 5000. */
	int32_t rel = (int32_t)(9u * half_mm_s) + 5000 * m->wind_speed_kph;
	int64_t total = still + (int64_t)rel * (rel < 0 ? -rel : rel) *
					(m->wind_coeff_centi * m->drafting_centi);

	return (total < 0) ? 0u : (uint64_t)total;
}

/* Sets speed_mm_s and resistance_n for a power in 0.25 W. */
static void solve_integer(struct trainer_model *m, uint32_t power_qw)
{
	/* 0.25 W in force x speed units, less the 16 bits both sides drop. */
	uint64_t power = power_qw * (3240000000000000ull >> 16);
	uint32_t mass_10g = m->user_weight_10g + 5u * m->bike_weight_50g;
	int32_t slope = m->crr_5e5; /* 5e-5 */
	int64_t still;              /* the terms that do not depend on speed */
	uint32_t lo = 0u;
	uint32_t hi = (uint32_t)TRAINER_SPEED_MAX_MS * 1000u;

	if (m->mode != TRAINER_MODE_BASIC) {
		slope += 2 * m->grade_centi_pct;
	}
	still = (int64_t)(mass_10g * 981u) * slope * 32400;
	if (m->mode == TRAINER_MODE_BASIC) {
		still += m->resistance_half_pct *
			 (TRAINER_MAX_RESISTANCE_N * 32400000000ll);
	}

	/* The lowest mm/s whose upper edge, half a unit above it, takes the
	 * power: the solution, rounded. */
	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2u;
		uint32_t edge = 2u * mid + 1u;

		if ((resistance_units(m, still, edge) >> 16) * edge < power) {
			lo = mid + 1u;
		} else {
			hi = mid;
		}
	}
	m->speed_mm_s = hi;
	m->resistance_n = (float)(uint32_t)(resistance_units(m, still, 2u * hi) >> 28) *
			  (float)(268435456.0 / 6.48e12);
}
#endif

/* A value that wanders around 0: a random step, and a pull back. */
static int16_t wander(uint32_t *seed, int16_t now, int32_t step, int32_t decay)
{
	uint32_t x = *seed;

	if (x == 0u) {
		return 0;
	}
	/* xorshift32, which never reaches 0. */
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*seed = x;
	return (int16_t)(now - now / decay +
			 (int32_t)((x >> 16) % (uint32_t)(2 * step + 1)) - step);
}

/* `value` with a wander applied. Up to 2^19. */
static uint32_t varied(uint32_t value, int16_t by)
{
	return (uint32_t)((int32_t)value + (int32_t)(value >> 2) * by / 4000);
}

/* ERG: one step of the rider against the brake. Integers in every build. */
static void ride_erg(struct trainer_model *m, uint32_t dt_ms)
{
	uint32_t dt = (dt_ms > 500u) ? 500u : dt_ms;
	uint32_t crank_mrpm = varied(m->cadence_rpm * 1000u, m->cadence_wander);
	uint32_t push = 0u;
	uint32_t brake;
	int32_t speed = (int32_t)m->speed_mm_s;

	brake = trainer_erg_step(&m->erg, &erg_cfg,
				 (uint16_t)((m->target_power_qw + 2u) / 4u), m->speed_mm_s,
				 (m->cadence_rpm != 0u) ? m->crank_rpm : 0, m->power_w, dt_ms);
	/* A real brake is not exactly what it was asked to be. */
	brake -= brake / 32u;

	if (m->cadence_rpm != 0u) {
		/* The rider feels the load, and pushes harder than that while
		 * they are below their cadence. */
		int32_t behind = (int32_t)(crank_mrpm * (m->gear_mm / 4u) / 15000u) - speed;
		int32_t most = (int32_t)(RIDE_TURN_N_M * 1000000u / m->gear_mm);
		int32_t p = (int32_t)m->push_mn;

		behind = (behind > RIDE_CATCH_UP_MM_S)	  ? RIDE_CATCH_UP_MM_S
			 : (behind < -RIDE_CATCH_UP_MM_S) ? -RIDE_CATCH_UP_MM_S
							  : behind;
		p += ((int32_t)brake - p) / 4 + behind * 8;
		p = (p < 0) ? 0 : (p > most) ? most : p;
		m->push_mn = (uint32_t)p;
		push = varied((uint32_t)p, m->effort_wander);
	} else {
		/* Freewheeling: the belt and the air stop the wheel. */
		m->push_mn = 0u;
		speed -= speed / 8 + 20;
	}

	speed += ((int32_t)push - (int32_t)brake) * (int32_t)dt / (int32_t)(RIDE_MASS_KG * 1000u);
	speed = (speed < 0) ? 0 : speed;
	m->speed_mm_s = (uint32_t)speed;
	speed = (m->cadence_rpm != 0u) ? speed * 60 / m->gear_mm : 0;
	m->crank_rpm = (uint8_t)((speed > 254) ? 254 : speed);
	m->resistance_n = (float)brake * 0.001f;
	/* What a trainer measures: the rider's force x speed. It includes what
	 * speeds the flywheel up, so it is not the brake's. */
	m->power_w = (uint16_t)((push / 10u * (m->speed_mm_s / 10u) + 5000u) / 10000u);
	m->erg_speed_low = m->erg.speed_low;
}

/* SIM and BASIC: the rider's power, and the speed it gives. */
static void ride_road(struct trainer_model *m)
{
	/* Not pedalling is no power. */
	uint32_t power_qw = (m->cadence_rpm == 0u)
				    ? 0u
				    : varied(m->rider_power_w * 4u, m->effort_wander);
	uint32_t crank;

#if defined(TRAINER_MODEL_INTEGER)
	solve_integer(m, power_qw);
#else
	float speed = trainer_model_solve_speed(m, (float)power_qw * 0.25f);

	m->speed_mm_s = (uint32_t)(speed * 1000.0f + 0.5f);
	m->resistance_n = trainer_model_resistance_n(m, speed);
#endif
	m->power_w = (uint16_t)((power_qw > 4u * 65535u) ? 65535u : (power_qw + 2u) / 4u);
	crank = (varied(m->cadence_rpm * 1000u, m->cadence_wander) + 500u) / 1000u;
	m->crank_rpm = (uint8_t)((crank > 254u) ? 254u : crank);
	m->erg_speed_low = false;
}

void trainer_model_tick(struct trainer_model *m, uint32_t dt_ms)
{
	m->effort_wander = wander(&m->seed, m->effort_wander, EFFORT_STEP, EFFORT_DECAY);
	m->cadence_wander = wander(&m->seed, m->cadence_wander, CADENCE_STEP, CADENCE_DECAY);
	if (m->mode == TRAINER_MODE_ERG) {
		ride_erg(m, dt_ms);
	} else {
		ride_road(m);
	}

	m->elapsed_ms += dt_ms;
	m->distance_um += (uint64_t)m->speed_mm_s * dt_ms;
}

void trainer_model_pages(const struct trainer_model *m,
			 const struct radiant_profile_energy *e,
			 struct radiant_profile_fec_general *g,
			 struct radiant_profile_fec_settings *s,
			 struct radiant_profile_fec_trainer *t)
{
	uint8_t state = (m->cadence_rpm != 0u) ? RADIANT_PROFILE_FEC_STATE_IN_USE
					       : RADIANT_PROFILE_FEC_STATE_READY;

	memset(g, 0, sizeof(*g));
	g->equipment_type = RADIANT_PROFILE_FEC_TYPE_TRAINER;
	g->elapsed_time_qs = (uint8_t)((m->elapsed_ms / 250u) & 0xFFu);
	g->distance_m = (uint8_t)((m->distance_um / 1000000u) & 0xFFu);
	g->distance_valid = true;
	g->speed_mm_s = (m->speed_mm_s > 0xFFFEu) ? 0xFFFEu
						  : (uint16_t)m->speed_mm_s;
	g->speed_valid = true;
	/* Capabilities bit 3: a real number for an unreal quantity. */
	g->speed_virtual = true;
	g->heart_rate_valid = false;
	g->hr_source = RADIANT_PROFILE_FEC_HR_SRC_INVALID;
	g->state = state;

	memset(s, 0, sizeof(*s));
	s->cycle_length_valid = false;
	/* SS8.8.4.1: the reported incline matches the commanded grade. The
	 * setter clamps it to page 17's +-100 %. */
	s->incline_centi_pct = m->grade_centi_pct;
	s->incline_valid = true;
	if (m->mode == TRAINER_MODE_BASIC) {
		s->resistance_half_pct = m->resistance_half_pct;
	} else {
		float share = m->resistance_n / (float)TRAINER_MAX_RESISTANCE_N;

		s->resistance_half_pct =
			(share >= 1.0f) ? 200u
					: (uint8_t)(share * 200.0f + 0.5f);
	}
	/* SS10.1.2.6: mandatory on a trainer. */
	s->resistance_valid = true;
	s->state = state;

	memset(t, 0, sizeof(*t));
	/* Copied, never accumulated here: one update, every channel. */
	t->event_count = e->event_count;
	t->cadence_rpm = m->crank_rpm;
	t->cadence_valid = true;
	t->acc_power_w = e->acc_power_w;
	t->inst_power_w = m->power_w;
	t->power_valid = true;
	/* No calibration and no user configuration required: the defaults
	 * stand in for a page 55 that never came, and SS10.1.2.6 allows the
	 * calibration bits to stay clear. */
	t->trainer_status = 0u;
	t->flags = m->erg_speed_low ? RADIANT_PROFILE_FEC_TARGET_POWER_SPEED_LOW
				    : RADIANT_PROFILE_FEC_TARGET_POWER_OK;
	t->state = state;
}

void trainer_model_echo(const struct trainer_model *m,
			struct radiant_profile_fec_cmd_wind_resistance *w,
			struct radiant_profile_fec_cmd_track_resistance *t)
{
	memset(w, 0, sizeof(*w));
	w->coefficient_centi = m->wind_coeff_centi;
	w->coefficient_valid = true;
	w->wind_speed_kph = m->wind_speed_kph;
	w->wind_speed_valid = true;
	w->drafting_centi = m->drafting_centi;
	w->drafting_valid = true;

	memset(t, 0, sizeof(*t));
	t->grade_centi_pct = m->grade_centi_pct;
	t->grade_valid = true;
	t->rolling_resistance = m->crr_5e5;
	t->rolling_resistance_valid = true;
}
