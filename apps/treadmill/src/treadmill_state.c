/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * treadmill_state.c - see treadmill_state.h for the units, the ownership rule
 * and the cadence trap.
 *
 * NO ZEPHYR HEADER, NO LOCK, NO CLOCK. That is what lets
 * apps/treadmill/tests/pages drive a whole simulated run in a ztest with no
 * radio and no kernel timing, the way apps/hrm_ble/tests/sim_sched drives the
 * beat scheduler.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "treadmill_state.h"

/* The reportable span of FE-C page 17's incline field, which is narrower than
 * page 51's commandable ±200.00 % grade. Clamping to the REPORTABLE range is
 * the right choice: a machine that accepted a +150 % command it could never
 * report back would answer every page 17 with a number that disagrees with the
 * command it just acknowledged. */
#define INCLINE_MIN_CENTI_PCT (-10000)
#define INCLINE_MAX_CENTI_PCT (10000)

/* No treadmill goes faster than this and the SDM speed field cannot express
 * it anyway (its integer part is a nibble). Clamping here means the SDM
 * encoder's own refusal is unreachable in practice rather than load-bearing. */
#define SPEED_MAX_MM_S 15996u

static int32_t clamp_incline(int32_t centi_pct)
{
	if (centi_pct < INCLINE_MIN_CENTI_PCT) {
		return INCLINE_MIN_CENTI_PCT;
	}
	if (centi_pct > INCLINE_MAX_CENTI_PCT) {
		return INCLINE_MAX_CENTI_PCT;
	}
	return centi_pct;
}

static uint32_t clamp_speed(uint32_t mm_s)
{
	return (mm_s > SPEED_MAX_MM_S) ? SPEED_MAX_MM_S : mm_s;
}

/* The MACHINE's range, for requests. clamp_incline()/clamp_speed() above are
 * the WIRE's, for what the deck reports it is actually doing. */
static int32_t clamp_target_incline(const struct treadmill_state *s,
				    int32_t centi_pct)
{
	if (centi_pct < s->min_incline_centi_pct) {
		return s->min_incline_centi_pct;
	}
	if (centi_pct > s->max_incline_centi_pct) {
		return s->max_incline_centi_pct;
	}
	return centi_pct;
}

static uint32_t clamp_target_speed(const struct treadmill_state *s,
				   uint32_t mm_s)
{
	return (mm_s > s->max_speed_mm_s) ? s->max_speed_mm_s : mm_s;
}

void treadmill_state_init(struct treadmill_state *s)
{
	if (s == NULL) {
		return;
	}
	memset(s, 0, sizeof(*s));
	/* READY, not ASLEEP and not IN_USE: the machine is powered and nobody
	 * is on it. This is the value phase 6's occupancy rule reads as
	 * "unoccupied", so starting anywhere else would publish a treadmill in
	 * use at power-up. */
	s->state = TREADMILL_STATE_READY;
	/* profile zeroed by the memset: nothing known; see
	 * TREADMILL_DEFAULT_MASS_10G. Gross, default walk-run thresholds. */
	treadmill_energy_init(&s->energy_ctx, 0u, 0u);
	s->gait_hint = TREADMILL_GAIT_AUTO;
	s->energy_gait = TREADMILL_GAIT_WALK;
	/* The wire's range until the app says what the machine can do. */
	s->min_incline_centi_pct = INCLINE_MIN_CENTI_PCT;
	s->max_incline_centi_pct = INCLINE_MAX_CENTI_PCT;
	s->max_speed_mm_s = SPEED_MAX_MM_S;
}

int treadmill_state_set_limits(struct treadmill_state *s,
			       int32_t min_incline_centi_pct,
			       int32_t max_incline_centi_pct,
			       uint32_t max_speed_mm_s)
{
	if (s == NULL || min_incline_centi_pct > 0 ||
	    max_incline_centi_pct < 0 || max_speed_mm_s == 0u) {
		return -EINVAL;
	}
	s->min_incline_centi_pct = clamp_incline(min_incline_centi_pct);
	s->max_incline_centi_pct = clamp_incline(max_incline_centi_pct);
	s->max_speed_mm_s = clamp_speed(max_speed_mm_s);
	s->target_incline_centi_pct =
		clamp_target_incline(s, s->target_incline_centi_pct);
	s->target_speed_mm_s = clamp_target_speed(s, s->target_speed_mm_s);
	return 0;
}

void treadmill_state_set_speed(struct treadmill_state *s, uint32_t mm_s)
{
	if (s != NULL) {
		s->belt_speed_mm_s = clamp_speed(mm_s);
	}
}

void treadmill_state_set_incline(struct treadmill_state *s, int32_t centi_pct)
{
	if (s != NULL) {
		s->incline_centi_pct = clamp_incline(centi_pct);
	}
}

int32_t treadmill_state_preview_incline(const struct treadmill_state *s,
					int32_t centi_pct)
{
	return (s == NULL) ? 0 : clamp_target_incline(s, centi_pct);
}

int treadmill_state_check_incline(const struct treadmill_state *s,
				  int32_t centi_pct)
{
	if (s == NULL) {
		return -EINVAL;
	}
	if (centi_pct < s->min_incline_centi_pct ||
	    centi_pct > s->max_incline_centi_pct) {
		return -ERANGE;
	}
	return 0;
}

int treadmill_state_check_speed(const struct treadmill_state *s, uint32_t mm_s)
{
	if (s == NULL) {
		return -EINVAL;
	}
	return (mm_s > s->max_speed_mm_s) ? -ERANGE : 0;
}

int32_t treadmill_state_request_incline(struct treadmill_state *s,
					int32_t centi_pct)
{
	if (s == NULL) {
		return 0;
	}
	s->target_incline_centi_pct = clamp_target_incline(s, centi_pct);
	return s->target_incline_centi_pct;
}

uint32_t treadmill_state_request_speed(struct treadmill_state *s, uint32_t mm_s)
{
	if (s == NULL) {
		return 0u;
	}
	s->target_speed_mm_s = clamp_target_speed(s, mm_s);
	return s->target_speed_mm_s;
}

int treadmill_state_command_incline(struct treadmill_state *s,
				    int32_t centi_pct, int32_t *adopted)
{
	int rc = treadmill_state_check_incline(s, centi_pct);

	if (rc != 0) {
		return rc;
	}
	s->target_incline_centi_pct = centi_pct;
	if (adopted != NULL) {
		*adopted = centi_pct;
	}
	return 0;
}

int treadmill_state_command_speed(struct treadmill_state *s, uint32_t mm_s,
				  uint32_t *adopted)
{
	int rc = treadmill_state_check_speed(s, mm_s);

	if (rc != 0) {
		return rc;
	}
	s->target_speed_mm_s = mm_s;
	if (adopted != NULL) {
		*adopted = mm_s;
	}
	return 0;
}

void treadmill_state_add_strides(struct treadmill_state *s, uint32_t n)
{
	if (s != NULL) {
		s->strides += n;
	}
}

void treadmill_state_set_cadence_16(struct treadmill_state *s,
				    uint32_t strides_min_16)
{
	if (s != NULL) {
		s->cadence_strides_min_16 = strides_min_16;
	}
}

void treadmill_state_set_heart_rate(struct treadmill_state *s, uint8_t bpm,
				    bool from_ant)
{
	if (s == NULL) {
		return;
	}
	s->heart_rate_bpm = bpm;
	/* Sticky once an ANT+ strap has been the source, because FE-C page
	 * 16's capabilities nibble reports WHERE the heart rate came from and
	 * flapping that field every time a strap drops a packet would have a
	 * head unit redraw its source icon four times a second. Cleared only
	 * when the reading itself goes away. */
	if (bpm == TREADMILL_HR_NONE) {
		s->hr_from_ant = false;
	} else if (from_ant) {
		s->hr_from_ant = true;
	}
}

void treadmill_state_set_state(struct treadmill_state *s, uint8_t fe_state)
{
	if (s == NULL || s->state == fe_state) {
		return;
	}

	/* §8.5.2.7.1: the lap event is a CHANGE of the toggle bit, not a value
	 * of it. A finished session is the one transition this machine treats
	 * as a lap; a real console's LAP button would call the same line. */
	if (fe_state == TREADMILL_STATE_FINISHED) {
		s->lap_toggle = !s->lap_toggle;
	}
	s->state = fe_state;
}

void treadmill_state_set_derived_state(struct treadmill_state *s, uint8_t fe_state)
{
	if (s != NULL) {
		s->state = fe_state;
	}
}

void treadmill_state_lap(struct treadmill_state *s)
{
	if (s != NULL) {
		s->lap_toggle = !s->lap_toggle;
	}
}

void treadmill_state_set_user_mass(struct treadmill_state *s, uint16_t mass_10g)
{
	if (s != NULL && mass_10g != 0u) {
		s->profile.mass_10g = mass_10g;
	}
}

void treadmill_state_set_profile(struct treadmill_state *s,
				 const struct treadmill_energy_profile *p)
{
	if (s == NULL || p == NULL) {
		return;
	}
	if (p->mass_10g != 0u) {
		s->profile.mass_10g = p->mass_10g;
	}
	if (p->height_mm != 0u) {
		s->profile.height_mm = p->height_mm;
	}
	if (p->age_y != 0u) {
		s->profile.age_y = p->age_y;
	}
	if (p->sex != TREADMILL_SEX_UNKNOWN) {
		s->profile.sex = p->sex;
	}
}

void treadmill_state_set_gait_hint(struct treadmill_state *s, uint8_t gait)
{
	if (s != NULL && (gait == TREADMILL_GAIT_AUTO || gait == TREADMILL_GAIT_WALK ||
			  gait == TREADMILL_GAIT_RUN)) {
		s->gait_hint = gait;
	}
}

void treadmill_state_set_external_rate(struct treadmill_state *s, uint32_t mw)
{
	if (s != NULL) {
		s->ext_rate_mw = mw;
		s->ext_rate_age_ms = 0u;
		s->ext_rate_valid = true;
	}
}

void treadmill_state_set_energy_config(struct treadmill_state *s, uint32_t run_above_mm_s,
				       uint32_t walk_below_mm_s, bool net)
{
	if (s != NULL) {
		treadmill_energy_init(&s->energy_ctx, run_above_mm_s, walk_below_mm_s);
		s->energy_net = net;
	}
}

/*
 * The integrator.
 *
 * Every accumulator keeps a micro-unit carry, because a 100 ms tick at
 * 3000 mm/s is 300 mm exactly but at 3333 mm/s is 333.3 mm, and dropping the
 * tenth loses 12 metres per hour - which is a whole percent of a 20 minute run
 * and is exactly the kind of error that looks like a calibration problem.
 */
void treadmill_state_tick(struct treadmill_state *s, uint32_t dt_ms)
{
	uint64_t distance_um;
	uint64_t tick_mm;
	int64_t  vertical_scaled; /* mm x 0.01 %, i.e. 1/10000 mm */

	if (s == NULL || dt_ms == 0u) {
		return;
	}

	/* FE-C §8.5.2.2: the elapsed-time accumulator advances only in the
	 * IN_USE state. Session time, not wall time. */
	if (s->state == TREADMILL_STATE_IN_USE) {
		s->elapsed_ms += dt_ms;
	}

	/* mm/s * ms = micrometres. 15996 * 4294967295 overflows 32 bits, so
	 * this is deliberately 64-bit even though dt_ms is small in practice. */
	distance_um = (uint64_t)s->belt_speed_mm_s * (uint64_t)dt_ms;
	distance_um += s->distance_carry_um;
	tick_mm = distance_um / 1000u;
	s->distance_mm += tick_mm;
	s->distance_carry_um = (uint32_t)(distance_um % 1000u);

	/*
	 * Vertical distance is grade x horizontal distance, and the grade is a
	 * PERCENT IN HUNDREDTHS - so the divisor is 10000 (100 for the percent,
	 * 100 for the hundredths) and not 100. Getting that wrong makes a 1 %
	 * incline climb like a 100 % one, and nothing downstream would question
	 * it: the field is an accumulator with no plausible range.
	 *
	 * The small-angle approximation (rise = run x grade, rather than
	 * run x sin(atan(grade))) is what every treadmill console does and what
	 * FE-C's own field means; at 15 % it is 1.1 % optimistic, well inside
	 * the resolution of a 0.1 m field.
	 */
	vertical_scaled = (int64_t)tick_mm * (int64_t)s->incline_centi_pct;
	if (vertical_scaled >= 0) {
		uint64_t up = (uint64_t)vertical_scaled + s->vertical_carry;

		s->pos_vertical_mm += (uint32_t)(up / 10000u);
		s->vertical_carry = (uint32_t)(up % 10000u);
	} else {
		uint64_t down = (uint64_t)(-vertical_scaled) + s->vertical_carry;

		/* The DESCENT accumulator is a MAGNITUDE and counts up while
		 * the deck goes down - FE-C page 19 byte 5 is unsigned. A
		 * signed accumulator here is the mistake that makes a downhill
		 * interval subtract from the climb total. */
		s->neg_vertical_mm += (uint32_t)(down / 10000u);
		s->vertical_carry = (uint32_t)(down % 10000u);
	}

	/*
	 * Energy, and it is an ESTIMATE that this file does not pretend
	 * otherwise about: treadmill_energy.c holds the models (LCDA walking,
	 * HWS with a known height, RE3 running, Mifflin-St Jeor rest) and their
	 * papers. The result feeds FE-C page 18, SDM page 3 and FTMS Expended
	 * Energy, all optional; no control decision anywhere depends on it.
	 *
	 * A rate the source computed itself wins while it is fresh - the
	 * console-MCU path - and is published as it stands.
	 */
	{
		uint32_t mw;

		if (s->ext_rate_valid) {
			s->ext_rate_age_ms = (s->ext_rate_age_ms > UINT32_MAX - dt_ms)
						     ? UINT32_MAX
						     : s->ext_rate_age_ms + dt_ms;
			if (s->ext_rate_age_ms > TREADMILL_EXT_RATE_STALE_MS) {
				s->ext_rate_valid = false;
			}
		}

		if (s->ext_rate_valid) {
			mw = s->ext_rate_mw;
		} else {
			struct treadmill_energy_in in = {
				.speed_mm_s = s->belt_speed_mm_s,
				.grade_centi_pct = s->incline_centi_pct,
				.gait_hint = s->gait_hint,
			};
			struct treadmill_energy_out out;

			treadmill_energy_eval(&s->energy_ctx, &s->profile, &in, &out);
			s->energy_gait = out.gait;
			mw = s->energy_net ? out.gross_mw - out.resting_mw : out.gross_mw;
		}

		{
			/*
			 * mW x ms = microjoules, and a milli-kcal is 4.184 J =
			 * 4 184 000 uJ: one divide, done last, so nothing is
			 * rounded twice. The product is at most 2^32 mW x
			 * 2^32 ms = 2^64 only for absurd inputs; a 20 kW
			 * figure on a 1 s tick is 2e10, nine orders inside.
			 */
			uint64_t num = (uint64_t)mw * (uint64_t)dt_ms;

			/* The RATE in 0.1 kcal/h: mW x 3600 s/h / 4184 J/kcal
			 * / 1000 mW/W x 10 = mW x 36 / 4184. Set here, on the
			 * tick, so a publish between ticks cannot read a zero
			 * delta (FE-C page 18 used to flicker to 0). */
			s->burn_rate_deci = (uint32_t)(((uint64_t)mw * 36u) / 4184u);

			num += s->energy_carry;
			s->energy_mkcal += num / 4184000ull;
			s->energy_carry = (uint32_t)(num % 4184000ull);
		}
	}
}

/* ── The conversions ────────────────────────────────────────────────────── */

uint8_t treadmill_cadence_strides_min(uint32_t strides_min_16)
{
	uint32_t whole = (strides_min_16 + 8u) / 16u; /* round to nearest */

	return (whole > 255u) ? 255u : (uint8_t)whole;
}

void treadmill_sdm_cadence(uint32_t strides_min_16, uint8_t *whole, uint8_t *frac)
{
	/* Truncate, not round: the fraction carries the rest. */
	if (strides_min_16 > (255u * 16u + 15u)) {
		*whole = 255u;
		*frac = 15u;
	} else {
		*whole = (uint8_t)(strides_min_16 / 16u);
		*frac = (uint8_t)(strides_min_16 % 16u);
	}
}

int16_t treadmill_ftms_incline_from_fec(int32_t centi_pct)
{
	/* Saturate first, which also keeps INT32_MIN away from the negation
	 * below. -327680 and +327670 are the inputs that land exactly on the
	 * int16 ends after rounding. */
	if (centi_pct < -327680) {
		centi_pct = -327680;
	} else if (centi_pct > 327670) {
		centi_pct = 327670;
	}
	/* Round to nearest, away from zero, so a small negative grade keeps
	 * its sign instead of becoming a positive zero. */
	if (centi_pct >= 0) {
		return (int16_t)((centi_pct + 5) / 10);
	}
	return (int16_t)(-((-centi_pct + 5) / 10));
}

int32_t treadmill_fec_incline_from_ftms(int16_t deci_pct)
{
	return (int32_t)deci_pct * 10;
}

uint16_t treadmill_ftms_speed_from_mm_s(uint32_t mm_s)
{
	/* 1 mm/s = 0.0036 km/h = 0.36 units of 0.01 km/h. Multiply first: at
	 * the 15996 mm/s ceiling this is 575856, comfortably inside 32 bits,
	 * and the field's own maximum is 65535 (655.35 km/h). */
	uint32_t centi_kph = (mm_s * 36u + 50u) / 100u;

	return (centi_kph > 0xFFFFu) ? 0xFFFFu : (uint16_t)centi_kph;
}

uint32_t treadmill_mm_s_from_ftms_speed(uint16_t centi_kph)
{
	return ((uint32_t)centi_kph * 100u + 18u) / 36u;
}

uint8_t treadmill_stride_length_cm(uint64_t distance_mm, uint32_t strides)
{
	uint64_t cm;

	if (strides == 0u) {
		return 0u;
	}
	/* mm per stride -> 0.01 m per stride is a divide by 10. The field is a
	 * byte, so 2.55 m is the ceiling; a stride longer than that is a
	 * measurement fault, and reporting the ceiling is less wrong than
	 * reporting the low byte of it. */
	cm = (distance_mm * 10u) / ((uint64_t)strides * 100u);
	return (cm > 255u) ? 255u : (uint8_t)cm;
}
