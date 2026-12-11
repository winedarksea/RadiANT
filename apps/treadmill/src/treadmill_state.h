/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * treadmill_state.h - ONE struct, ONE owner, SI units.
 *
 * ─── Why a state module at all ─────────────────────────────────────────────
 *
 * This node has five outputs: ANT+ FE-C, ANT+ SDM, BLE FTMS, BLE RSC, and
 * (phase 6) whatever a dongle makes of the FE-C stream. Each wants the same
 * physical facts in a different unit at a different resolution with a different
 * sentinel. If each encoder kept its own copy, then a belt speed set once would
 * become five numbers that agree at first and then drift, and the drift would
 * be invisible from any single receiver.
 *
 * So: ONE struct, in SI-ish units chosen to be exact rather than convenient,
 * and every encoder reads it. Nothing else holds a copy. The conversions live
 * at the bottom of this header, one function per direction, each with its own
 * unit test - because "the RSC cadence is twice the SDM cadence" written down
 * in four places is the same statement made four chances to be wrong.
 *
 * ─── The units, and why these ──────────────────────────────────────────────
 *
 * Millimetres and millimetres per second, not metres and floats. Every output
 * format this node has is an integer with a fixed denominator (1/256 m/s,
 * 0.001 m/s, 0.01 km/h, 1/16 m), and integer millimetres divide into all of
 * them without a rounding mode to argue about. There is no floating point
 * anywhere in this application and that is deliberate: a treadmill's distance
 * accumulator runs for hours and a float loses its last millimetre long before
 * it loses its first metre.
 *
 * Incline is 0.01 % because that is FE-C's unit and the finer of the two (FTMS
 * is 0.1 %), so the conversion that loses information runs on the way OUT and
 * never on the way in.
 *
 * ─── No kernel here ────────────────────────────────────────────────────────
 *
 * treadmill_state.c includes no Zephyr header, takes no lock and reads no
 * clock. It is advanced by being TOLD how much time passed. That is what lets
 * apps/treadmill/tests/pages compile it and drive a whole simulated run in a
 * ztest with no radio - the same trick apps/hrm_ble/src/hrm_sim_sched.c uses
 * and for the same reason.
 *
 * ─── The concurrency rule, which is the app's and not this file's ──────────
 *
 * There is NO LOCK in here. The rule that makes that safe is stated in
 * treadmill_source.h: everything that touches this struct runs on the system
 * workqueue, and a source reporting from an ISR stores a value and submits
 * work rather than calling in. Read that header before adding a caller.
 */

#ifndef TREADMILL_STATE_H_
#define TREADMILL_STATE_H_

#include <stdbool.h>
#include <stdint.h>

#include "treadmill_energy.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The FE state values, spelled here as well so this header does not drag
 * radiant_profile_fec.h into the ztest that exercises the conversions. Asserted equal
 * to PROFILE_FEC_STATE_* in treadmill_state.c. */
#define TREADMILL_STATE_ASLEEP   1u
#define TREADMILL_STATE_READY    2u
#define TREADMILL_STATE_IN_USE   3u
#define TREADMILL_STATE_FINISHED 4u

/* "No heart rate reading", which is 0 on ANT+ heart rate and on FE-C page 16
 * is the separate sentinel 0xFF. The encoders translate; this struct carries
 * the physiology and not a wire value. */
#define TREADMILL_HR_NONE 0u

struct treadmill_state {
	/* ── The commanded and measured setpoints ───────────────────────── */

	uint32_t belt_speed_mm_s;   /* what the belt is actually doing */
	int32_t  incline_centi_pct; /* what the deck is actually at, 0.01 % */

	/* What a controller last asked for, over FE-C page 51 or the FTMS
	 * control point - the two land HERE, in one place, which is the whole
	 * symmetry this application exists to get right. The simulator ramps
	 * `incline_centi_pct` towards this; a real machine's actuator would. */
	int32_t target_incline_centi_pct;
	uint32_t target_speed_mm_s;

	/* ── The accumulators, which are what survive a lost packet ─────── */

	uint64_t distance_mm;      /* belt distance, monotone within a session */
	uint32_t elapsed_ms;       /* SESSION time: advances only while IN_USE */
	uint32_t strides;          /* one per TWO footfalls */
	uint32_t pos_vertical_mm;  /* climbed, magnitude */
	uint32_t neg_vertical_mm;  /* descended, magnitude - also positive */

	/* MILLI-kilocalories, and the finer unit is not fussiness: FE-C page
	 * 18 and FTMS both report WHOLE kcal, and at ~13 kcal/min a whole-kcal
	 * accumulator that truncated every 100 ms tick would report about a
	 * twentieth of the energy actually burned. Whole kcal is
	 * `energy_mkcal / 1000` at the point of use. */
	uint64_t energy_mkcal;
	/* The estimate's current RATE, 0.1 kcal/h (FE-C page 18), set by the
	 * tick from the same product as energy_mkcal. */
	uint32_t burn_rate_deci;

	/* Fractional carry for the accumulators above, so that integrating a
	 * 3000 mm/s belt on a 100 ms tick does not lose 0.4 mm per tick and
	 * about 14 metres per hour. Not part of the reported state. */
	uint32_t distance_carry_um;   /* micrometres, 0..999 */
	uint32_t vertical_carry;      /* units of 1/10000 mm - the denominator
				       * of `mm x centi_percent`, not a length */
	/* The REMAINDER of the energy divide, in the numerator's own units
	 * (mW x ms = microjoules; 4 184 000 of them make a milli-kcal). Carried rather than dropped for the same
	 * reason distance_carry_um is: a tick's worth of rounding is nothing
	 * and an hour's worth of it is a visible error. */
	uint32_t energy_carry;

	/* ── The instantaneous readings ─────────────────────────────────── */

	/* 1/16 strides per minute, which is SDM's resolution and the finest of
	 * the three cadence units this node emits. FE-C page 19 wants whole
	 * strides/min and BLE RSC wants whole STEPS/min; both conversions are
	 * at the bottom of this header. */
	uint32_t cadence_strides_min_16;

	uint8_t heart_rate_bpm; /* TREADMILL_HR_NONE for no reading */
	bool    hr_from_ant;    /* true once an ANT+ strap is the source */

	uint8_t state; /* TREADMILL_STATE_* */
	bool    lap_toggle;

	/* ── The calorie estimate's inputs (treadmill_energy.h) ──────────── */

	/* What is known about the user: mass from FE-C page 55 or the source,
	 * height/age/sex from the source only. 0 in a field is "not known"; an
	 * unknown mass uses TREADMILL_DEFAULT_MASS_10G. The LATEST NON-ZERO
	 * write of each field wins, whoever wrote it. Not part of the reported
	 * state. */
	struct treadmill_energy_profile profile;
	/* The estimator's gait hysteresis, and the source's gait override
	 * (TREADMILL_GAIT_AUTO for none). energy_gait is the gait the last tick
	 * evaluated, for tests and logs. */
	struct treadmill_energy_ctx energy_ctx;
	uint8_t gait_hint;
	uint8_t energy_gait;
	/* true: report net (gross - resting) instead of gross. From
	 * CONFIG_TREADMILL_ENERGY_NET via treadmill_state_set_energy_config(). */
	bool energy_net;
	/* A rate the SOURCE computed (a console MCU's own figure), mW, used as
	 * it stands instead of the estimate while fresh: ext_rate_age_ms counts
	 * tick time since the last report and the figure lapses past
	 * TREADMILL_EXT_RATE_STALE_MS. No clock: the tick is the clock. */
	uint32_t ext_rate_mw;
	uint32_t ext_rate_age_ms;
	bool ext_rate_valid;

	/* ── The machine's commandable range ─────────────────────────────── */

	/* What the deck and belt can physically do, set once at boot by
	 * treadmill_state_set_limits() from CONFIG_TREADMILL_MIN/MAX_*. Every
	 * request path is bounded by these - FE-C page 51 included, which has
	 * no range characteristic of its own and will happily carry +200 %.
	 * Not part of the reported state. */
	int32_t  min_incline_centi_pct;
	int32_t  max_incline_centi_pct;
	uint32_t max_speed_mm_s;
};

/* How long a source-reported energy rate stands without a fresh report. Three
 * seconds: a console reporting once a second can miss two. */
#define TREADMILL_EXT_RATE_STALE_MS 3000u

void treadmill_state_init(struct treadmill_state *s);

/*
 * Advance the physics by `dt_ms`.
 *
 * Integrates distance, vertical distance and energy from the CURRENT belt
 * speed and incline, and advances the session clock only while the state is
 * IN_USE - which is FE-C's own rule for its elapsed-time accumulator
 * (§8.5.2.2) and is why differencing that field across a pause understates the
 * interval. Strides are NOT integrated here: they arrive as events from the
 * source, because a stride is an edge and integrating a cadence into a count
 * is the same class of mistake apps/hrm_ble/src/hrm_sensor.h rejects for
 * heartbeats.
 */
void treadmill_state_tick(struct treadmill_state *s, uint32_t dt_ms);

/* The belt is doing this now. */
void treadmill_state_set_speed(struct treadmill_state *s, uint32_t mm_s);

/* The deck is at this now. Clamped to the reportable ±100.00 %. */
void treadmill_state_set_incline(struct treadmill_state *s, int32_t centi_pct);

/*
 * The machine's range. Until this is called the limits are the wire's own
 * (incline +-100.00 %, the span page 17 can report; speed 15996 mm/s, the
 * most SDM can express), so a caller that never sets them behaves as before.
 *
 * The range must contain 0 - Reset and the FE-C "assume flat" sentinel both
 * command it - and is narrowed into the wire span if wider. Returns -EINVAL
 * and changes nothing when min > 0, max < 0 or max_speed_mm_s is 0. The
 * current targets are pulled into the new range.
 */
int treadmill_state_set_limits(struct treadmill_state *s,
			       int32_t min_incline_centi_pct,
			       int32_t max_incline_centi_pct,
			       uint32_t max_speed_mm_s);

/*
 * A controller asked for this. BOTH control paths land here - FE-C page 51 and
 * the FTMS control point - so a grade set over ANT+ is immediately visible over
 * BLE and the other way round.
 *
 * TWO FLAVOURS, because the two kinds of command mean different things:
 *
 *   request_*()  SIMULATION. FE-C page 51's grade and the BLE grade seam are
 *                a virtual road, not an order to the deck; the road may be
 *                steeper than the machine. CLAMPS to the machine range and
 *                returns the value adopted, which goes to the actuator.
 *                Page 71 still echoes the controller's raw request with
 *                PASS (the machine is doing the closest thing it can);
 *                page 17 then reports the clamped incline.
 *
 *   command_*()  EXPLICIT. FTMS Set Target Inclination / Speed name a
 *                setpoint, and the client was told the legal span by the
 *                Supported Range characteristics. Out of range is REFUSED:
 *                -ERANGE, target unchanged, *adopted untouched. 0 on success
 *                with *adopted (may be NULL) set to the new target.
 *
 * Neither talks to the actuator - the caller passes the adopted value to
 * treadmill_source and maps that result at its own radio's edge.
 *
 * THE TARGET MOVES ONLY AFTER THE SOURCE ACCEPTS. A target the actuator
 * refused would be a lie that other code acts on (FTMS Reset decides from
 * target_incline_centi_pct whether the deck needs levelling). So a caller
 * works out the adopted value with the const preview functions below, drives
 * it, and calls request_*()/command_*() with that value only on acceptance:
 *
 *   preview_incline()        what request_incline() would adopt (the clamp).
 *   check_incline/_speed()   what command_*() would answer: 0 or -ERANGE.
 */
int32_t treadmill_state_preview_incline(const struct treadmill_state *s,
					int32_t centi_pct);
int treadmill_state_check_incline(const struct treadmill_state *s,
				  int32_t centi_pct);
int treadmill_state_check_speed(const struct treadmill_state *s, uint32_t mm_s);
int32_t treadmill_state_request_incline(struct treadmill_state *s,
					int32_t centi_pct);
uint32_t treadmill_state_request_speed(struct treadmill_state *s,
				       uint32_t mm_s);
int treadmill_state_command_incline(struct treadmill_state *s,
				    int32_t centi_pct, int32_t *adopted);
int treadmill_state_command_speed(struct treadmill_state *s, uint32_t mm_s,
				  uint32_t *adopted);

/* One stride, i.e. two footfalls. */
void treadmill_state_add_strides(struct treadmill_state *s, uint32_t n);

/* 1/16 strides per minute. */
void treadmill_state_set_cadence_16(struct treadmill_state *s,
				    uint32_t strides_min_16);

void treadmill_state_set_heart_rate(struct treadmill_state *s, uint8_t bpm,
				    bool from_ant);

/* Sets the FE state and flips the lap toggle when a session ends, which is
 * what FE-C §8.5.2.7.1 defines a lap event as - a CHANGE of the bit, not a
 * value of it. */
void treadmill_state_set_state(struct treadmill_state *s, uint8_t fe_state);

/* Set the FE state WITHOUT the lap event: the state the session derives
 * (PAUSED and SAFETY_STOP also read FINISHED) is not a finished session. */
void treadmill_state_set_derived_state(struct treadmill_state *s, uint8_t fe_state);

/* A lap event: flip the toggle (§8.5.2.7.1). Called when the SOURCE reports
 * FINISHED, which is what a899c1c toggled on. */
void treadmill_state_lap(struct treadmill_state *s);

/* FE-C page 55's user weight, 0.01 kg. 0 leaves the current mass. */
void treadmill_state_set_user_mass(struct treadmill_state *s,
				   uint16_t mass_10g);

/* The source's user profile. Each NON-ZERO field replaces the stored one;
 * a zero field leaves it (zero is "this writer does not know"). Page 55 and
 * the source can both set the mass: the later non-zero write wins. */
void treadmill_state_set_profile(struct treadmill_state *s,
				 const struct treadmill_energy_profile *p);

/* The source's gait override; TREADMILL_GAIT_AUTO hands the choice back to
 * the speed thresholds. Anything else is ignored. */
void treadmill_state_set_gait_hint(struct treadmill_state *s, uint8_t gait);

/* A metabolic rate the source computed itself, mW. Published as it stands
 * (neither the estimate nor the gross/net choice applies) until it is
 * TREADMILL_EXT_RATE_STALE_MS of tick time old. */
void treadmill_state_set_external_rate(struct treadmill_state *s, uint32_t mw);

/* The estimate's build-time choices: the walk-run thresholds (0 = default)
 * and gross or net. Once, at boot; treadmill_state_init() sets the defaults
 * (2100 / 1900 mm/s, gross). */
void treadmill_state_set_energy_config(struct treadmill_state *s, uint32_t run_above_mm_s,
				       uint32_t walk_below_mm_s, bool net);

/* ---------------------------------------------------------------------------
 * The conversions. ONE function per direction, each unit-tested.
 * ---------------------------------------------------------------------------
 *
 * THE ONE THAT WILL BE GOT WRONG IS CADENCE, and it is worth being blunt about
 * it. Three outputs, two units:
 *
 *   FE-C page 19   strides per minute        (one stride = two footfalls)
 *   ANT+ SDM       strides per minute, 1/16  (same quantity, finer)
 *   BLE RSC        STEPS per minute          (twice the number)
 *
 * Nordic's rscs.h (which this node no longer uses) commented its cadence field as "1 unit = 1 stride/minute",
 * but its own sample (nrf/samples/bluetooth/peripheral_rscs/src/main.c)
 * simulates 150-180, which is steps: strides would be 75-90. Steps per minute
 * is what real clients expect and what this node emits. If exactly one of the
 * three outputs is ever wrong by a factor of two, it will be this one.
 */

/* Whole strides per minute, for FE-C page 19. Rounds to nearest. */
uint8_t treadmill_cadence_strides_min(uint32_t strides_min_16);

/*
 * The ANT+ SDM split of the same cadence: *whole = floor(strides/16) and
 * *frac = the 1/16 remainder, saturating at 255 + 15/16. NOT the rounded
 * FE-C value plus the fraction: 85.5 strides/min would then read 86.5.
 */
void treadmill_sdm_cadence(uint32_t strides_min_16, uint8_t *whole, uint8_t *frac);

/* Whole STEPS per minute, for BLE RSC, is radiant_ble_rscs_cadence_from_strides16()
 * in <radiant/radiant_ble_rscs.h> (moved into the module with the RSC service):
 * twice the strides, doubled before rounding, clamped at 255. */

/*
 * FE-C's 0.01 % to FTMS's 0.1 %, rounding to nearest and away from zero so a
 * commanded -0.05 % does not come back as 0.0 % with the sign lost.
 * Saturates at the int16 ends: a wrap would turn a steep descent into a
 * climb, which a clamp downstream would then send to the machine maximum.
 */
int16_t treadmill_ftms_incline_from_fec(int32_t centi_pct);

/* FTMS's 0.1 % back to FE-C's 0.01 %. Exact - this is the direction that
 * gains resolution rather than losing it, which is why the state struct keeps
 * the finer unit. */
int32_t treadmill_fec_incline_from_ftms(int16_t deci_pct);

/* mm/s to FTMS's 0.01 km/h. 1 mm/s is 0.0036 km/h, so the factor is 36/100
 * and the multiply happens first. */
uint16_t treadmill_ftms_speed_from_mm_s(uint32_t mm_s);

/* FTMS's 0.01 km/h back to mm/s. */
uint32_t treadmill_mm_s_from_ftms_speed(uint16_t centi_kph);

/* BLE RSC's speed (1/256 m/s) and Total Distance (0.1 m, NOT metres - FTMS
 * Total Distance IS metres; the two fields look alike) are
 * radiant_ble_rscs_speed_from_mm_s() and radiant_ble_rscs_total_distance_dm()
 * in <radiant/radiant_ble_rscs.h>; treadmill_rsc.c maps this state onto them. */

/* Stride length in 0.01 m, from distance and stride count - FE-C page 17's
 * "cycle length" and RSC's "instantaneous stride length" are the same
 * quantity in the same unit, which is the one piece of luck in this file.
 * Returns 0 when there are no strides to divide by. */
uint8_t treadmill_stride_length_cm(uint64_t distance_mm, uint32_t strides);

#ifdef __cplusplus
}
#endif

#endif /* TREADMILL_STATE_H_ */
