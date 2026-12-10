/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sensor_power.h - one power snapshot drives both radios: the ANT+
 * Bicycle Power master (radiant_profile_power.h) and the SIG Cycling Power
 * Service (radiant_ble_cps.h). CONFIG_RADIANT_SENSOR_POWER. Modelled on
 * radiant_sensor_hr.h.
 *
 * WHAT IT IS. A kernel-free state machine the power driver feeds and both
 * radios read. The driver reports in one of two shapes (the two kinds of
 * sensor Bicycle Power Rev 5.1 sections 4.1.2 and 7 define):
 *
 *   PERIODIC  radiant_sensor_power_update(): power P and cadence over an
 *             interval (end - dt, end] - a power-only sensor updating at a
 *             regular interval (Table 7-2).
 *   CRANK     radiant_sensor_power_revolution(): one call per completed
 *             crank revolution with its event time in 1/1024 s and either
 *             the revolution's average torque (1/32 N.m) or its energy
 *             (mJ) - an event-synchronous crank torque sensor (Table 7-3).
 *
 * From the same report it:
 *   - credits the device's ONE energy accumulator (radiant_profile_energy.h:
 *     P x dt, the only place energy is credited) and copies the legacy pair
 *     into page 0x10 (radiant_profile_power_event());
 *   - in CRANK mode advances page 0x12's crank series
 *     (radiant_profile_power_torque_event()), its period from the event
 *     times and its torque as differences of running totals, so no rounding
 *     accumulates;
 *   - keeps the CPS snapshot: Instantaneous Power, cumulative crank
 *     revolutions and the last crank event time (real ones in CRANK mode,
 *     synthesised from the cadence in PERIODIC mode, so a collector that
 *     takes cadence from crank data - Zwift does - sees it), accumulated
 *     torque (CRANK mode), and accumulated energy in kJ.
 *
 * LIFETIME COUNTERS. Crank revolutions (UINT32; CPS carries the low 16 bits)
 * and energy (UINT64 joules, so only the CPS kJ field wraps, modulo 65536
 * kJ; the accumulator under it counts one boot in UINT32 J) count from the
 * values radiant_sensor_power_restore() gives at boot - the application
 * persists radiant_sensor_power_lifetime() with radiant_sensor_settings_update()
 * (a running value: written on a disconnect, never per revolution).
 *
 * STALENESS (`stale_ms`). Every report refreshes a deadline. When it passes:
 *   - Instantaneous Power is 0 and cadence invalid on BLE;
 *   - CRANK: the next revolution is only a new baseline (a coast: no energy,
 *     no page 0x12 event - the ANT+ pages repeat, as section 10.4.1.2 wants
 *     of a coasting crank sensor). A revolution longer than stale_ms is a
 *     coast too, whatever the clock says;
 *   - PERIODIC: radiant_sensor_power_tick() posts a 0 W update covering the
 *     silence on every call while stale, so ANT+ page 0x10 shows 0 W with its
 *     event count still advancing (what a stopped power-only meter sends)
 *     instead of repeating the last power for ever.
 *
 * ONE CALIBRATION SEAM. The driver's zero_offset() hook is reached from both
 * radios: ANT+ page 0x01 manual zero (radiant_sensor_power_ant_cal()) and the
 * CPS Control Point's Start Offset Compensation (radiant_sensor_power_ble_cal()).
 * One calibration at a time: a request from either radio while another is in
 * flight is refused (ANT+: a failure response 0xAF; BLE: -EBUSY, which the
 * Control Point answers Operation Failed). The driver reports with
 * radiant_sensor_power_cal_result(), from inside the hook or later, passing
 * the token the hook was given: a result carrying any other token (a
 * calibration already timed out or cancelled, whose slot a newer request from
 * the other radio may hold) is dropped, never routed to the newer one. The
 * result goes back to whichever radio asked: page 0x01 0xAC/0xAF with the
 * offset through the power master, or the BLE callback (the CPS glue's
 * radiant_ble_cps_offset_done(): Success with the SINT16 offset, or
 * Operation Failed). A driver that never answers is failed after
 * `cal_timeout_ms` by radiant_sensor_power_tick(); an application that stops
 * ticking (a sleep) fails it first with radiant_sensor_power_cal_cancel(), so
 * the slot is not held while nothing can time it out. An ANT+ auto zero
 * configuration request (0xAB) is refused: auto zero is not supported.
 *
 * TIME is the device clock in counts of 1/32768 s (RADIANT_PROFILE_ENERGY_HZ),
 * the same clock the energy accumulator runs on.
 *
 * ONE CONTEXT. Every function here is called from one serialised context,
 * or under one caller lock - the same lock the power master needs
 * (radiant_profile_power.h's THREADING rule). The driver hook and the BLE
 * callback run inside these calls.
 */
#ifndef RADIANT_SENSOR_POWER_H_
#define RADIANT_SENSOR_POWER_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_ble_cps.h>
#include <radiant/radiant_profile_energy.h>
#include <radiant/radiant_profile_power.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The BLE Measurement period: CPS leaves it to the sensor; 1 s is what
 * collectors expect and suits a 1 s connection interval. */
#define RADIANT_SENSOR_POWER_NOTIFY_MS 1000u

/* The longest revolution page 0x12 can carry: its period field is UINT16 in
 * 1/2048 s, so 32767/1024 s. Longer is a coast. */
#define RADIANT_SENSOR_POWER_REV_MAX_1024 0x7FFFu

/* The largest Instantaneous Power CPS can carry (SINT16). */
#define RADIANT_SENSOR_POWER_BLE_MAX_W 32767

enum radiant_sensor_power_mode {
	RADIANT_SENSOR_POWER_PERIODIC = 0,
	RADIANT_SENSOR_POWER_CRANK,
};

enum radiant_sensor_power_origin {
	RADIANT_SENSOR_POWER_CAL_NONE = 0,
	RADIANT_SENSOR_POWER_CAL_ANT,
	RADIANT_SENSOR_POWER_CAL_BLE,
};

/* The driver's calibration hook. zero_offset(): start a zero offset
 * calibration; return 0 when started (the result follows with
 * radiant_sensor_power_cal_result(..., token, ...), which it may call before
 * returning), or a negative errno when it cannot (the request fails). The
 * token names this request; hand it back unchanged. NULL: not supported. */
struct radiant_sensor_power_driver {
	int (*zero_offset)(void *user, uint32_t token);
	void *user;
};

struct radiant_sensor_power_cfg {
	/* The ANT+ master; NULL for none (a BLE-only sensor). */
	struct radiant_profile_power *pw;
	/* The device's one energy accumulator, with its clock started
	 * (radiant_profile_energy_start()) or an update taken. Required. */
	struct radiant_profile_energy *energy;
	enum radiant_sensor_power_mode mode;
	uint32_t stale_ms;        /* 1..60000 */
	uint32_t cal_timeout_ms;  /* a calibration not answered is failed */
	struct radiant_sensor_power_driver driver;
	/* A BLE-originated calibration's result: radiant_ble_cps_offset_done()
	 * in an image with the service. NULL: BLE calibration refused. */
	void (*ble_cal_done)(bool success, int16_t raw_offset, void *user);
	void *ble_user;
};

/* One periodic report: P over (end - dt, end], cadence in rpm or
 * RADIANT_PROFILE_POWER_INVALID_CADENCE. */
struct radiant_sensor_power_sample {
	uint64_t end;
	uint32_t dt;
	uint16_t power_w;
	uint8_t cadence_rpm;
};

/* One completed crank revolution. */
struct radiant_sensor_power_rev {
	uint64_t now;          /* device clock at delivery: the interval's end */
	uint16_t time_1024;    /* event time, 1/1024 s, free running (wraps) */
	bool by_energy;        /* false: torque_32nm; true: energy_mj */
	uint16_t torque_32nm;  /* average torque over the revolution, 1/32 N.m */
	uint32_t energy_mj;    /* the revolution's energy, mJ */
};

struct radiant_sensor_power {
	struct radiant_sensor_power_cfg cfg;
	uint64_t stale_ticks;
	uint64_t cal_ticks;

	/* The latest report. */
	uint16_t power_w;
	uint8_t cadence;          /* RADIANT_PROFILE_POWER_INVALID_CADENCE when none */
	bool armed;               /* the deadline below is running */
	uint64_t deadline;

	/* CRANK: the baseline revolution. */
	bool have_baseline;
	uint16_t last_time_1024;
	uint64_t energy_mj_total; /* revolution energy, for the torque totals */
	uint64_t torque_total;    /* 1/32 N.m: page 0x12 and CPS from one total */

	/* PERIODIC: the revolution fraction, in rpm x 1/32768 s. */
	uint64_t rev_frac;

	/* The CPS crank data and the lifetime counters. */
	uint32_t crank_revs;
	uint16_t crank_time_1024;
	bool have_crank_event;
	uint64_t energy_base_j;   /* lifetime joules before this boot */

	/* Pedal balance (radiant_sensor_power_set_balance()). */
	bool balance_valid;
	bool balance_right;
	uint8_t balance_pct;

	/* BLE cadence. */
	bool notifying;
	uint64_t next_notify;

	/* The calibration seam. */
	enum radiant_sensor_power_origin cal_origin;
	uint64_t cal_deadline;
	uint32_t cal_token;       /* the request in flight's token; never 0 */
	int16_t last_offset;
	uint32_t cals;            /* calibrations completed (diagnostic) */
};

/* -EINVAL for NULL, no energy accumulator, stale_ms outside 1..60000. */
int radiant_sensor_power_init(struct radiant_sensor_power *p,
			      const struct radiant_sensor_power_cfg *cfg);

/* Switch the report shape (the application re-initialised the master for
 * it): the crank baseline and the revolution fraction start again; the
 * lifetime counters and the calibration carry on. */
void radiant_sensor_power_set_mode(struct radiant_sensor_power *p,
				   enum radiant_sensor_power_mode mode);

/*
 * A periodic report (either mode: in CRANK mode it is the part-revolution an
 * application credits before a mode switch or a sleep, with no crank data).
 * dt is clamped to the accumulator's overlap floor. Returns 0, or the energy
 * accumulator's error (nothing then reaches either radio).
 */
int radiant_sensor_power_update(struct radiant_sensor_power *p,
				const struct radiant_sensor_power_sample *s);

/*
 * A completed crank revolution (CRANK mode; -EINVAL otherwise). Returns 1
 * when it was a revolution (energy credited, page 0x12 and 0x10 advanced,
 * the CPS crank data advanced), 0 when it was only a baseline (the first
 * after init, a mode switch or staleness, a zero or too long period), or the
 * energy accumulator's error.
 */
int radiant_sensor_power_revolution(struct radiant_sensor_power *p,
				    const struct radiant_sensor_power_rev *r);

/* CRANK: a revolution starts at `time_1024` (a stroke after a coast, when the
 * driver knows the start rather than a previous end): a baseline, nothing
 * credited. */
void radiant_sensor_power_crank_baseline(struct radiant_sensor_power *p, uint16_t time_1024,
					 uint64_t now);

/* Pedal balance: `percent` 0..100, the right pedal's share when `right`,
 * else an undifferentiated share; percent > 100 clears it. Page 0x10's
 * byte 2 and the CPS Pedal Power Balance (reference left when known). */
void radiant_sensor_power_set_balance(struct radiant_sensor_power *p, uint8_t percent,
				      bool right);

/* Housekeeping from the application's tick: staleness (see above) and the
 * calibration timeout. Returns true when the reading went stale on this
 * call. */
bool radiant_sensor_power_tick(struct radiant_sensor_power *p, uint64_t now);

/* Instantaneous power now: the latest report, 0 when stale. */
uint16_t radiant_sensor_power_watts(const struct radiant_sensor_power *p, uint64_t now);

/* The CPS Measurement as it stands. */
void radiant_sensor_power_meas(const struct radiant_sensor_power *p, uint64_t now,
			       struct radiant_ble_cps_meas *m);

/* The tick's BLE decision, as radiant_sensor_hr_ble_step(): true when a
 * measurement is due (1 Hz while a collector is subscribed), *m filled. */
bool radiant_sensor_power_ble_step(struct radiant_sensor_power *p, uint64_t now,
				   bool subscribed, struct radiant_ble_cps_meas *m);

/* Lifetime counters, to persist, and to restore at boot (before reports). */
void radiant_sensor_power_lifetime(const struct radiant_sensor_power *p, uint32_t *crank_revs,
				   uint64_t *energy_j);
void radiant_sensor_power_restore(struct radiant_sensor_power *p, uint32_t crank_revs,
				  uint64_t energy_j);

/*
 * An ANT+ page 0x01 request (the acknowledged data body). Returns 0 when a
 * zero offset calibration started (its response follows the result);
 * -EALREADY for a repeat of a request still being serviced (ignore it);
 * -ENOTSUP for an auto zero configuration request (answered 0xAF); -EBUSY
 * when a BLE calibration is in flight (answered 0xAF); the driver's error
 * (answered 0xAF); -EINVAL for a body that is not a page 0x01 request this
 * sensor answers, or no power master.
 */
int radiant_sensor_power_ant_cal(struct radiant_sensor_power *p, const uint8_t *body,
				 uint64_t now);

/*
 * A CPS Start Offset Compensation. 0: started, the result reaches
 * cfg.ble_cal_done (possibly before this returns). -EBUSY while any
 * calibration is in flight, -ENOTSUP without a hook or a BLE callback, or the
 * driver's error: answer the Control Point at once (nothing else will).
 */
int radiant_sensor_power_ble_cal(struct radiant_sensor_power *p, uint64_t now);

/* The driver's result for the request `token` names. Routes it to the
 * origin and returns that origin, or RADIANT_SENSOR_POWER_CAL_NONE (nothing in
 * flight, or a stale token - a request already failed: dropped). */
enum radiant_sensor_power_origin radiant_sensor_power_cal_result(struct radiant_sensor_power *p,
								 uint32_t token, bool success,
								 int16_t offset);

/* Fail the calibration in flight now, to its origin (as the timeout does);
 * its token goes stale. For an application about to stop calling
 * radiant_sensor_power_tick() (a sleep). Returns the origin failed, or NONE. */
enum radiant_sensor_power_origin radiant_sensor_power_cal_cancel(struct radiant_sensor_power *p);

/* Whether a calibration is in flight. */
bool radiant_sensor_power_cal_busy(const struct radiant_sensor_power *p);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_SENSOR_POWER_H_ */
