/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The power snapshot both radios read. Pure: no kernel, no radio. See
 * <radiant/radiant_sensor_power.h> for the rules; radiant/tests/cps states
 * each one as a test.
 */

#include <errno.h>
#include <string.h>

#include <radiant/radiant_sensor_power.h>

/* 2 pi as 710/113 (relative error 8.5e-8): 1/32 N.m over one revolution is
 * 2 pi / 32 J, so torque units = mJ x 32 x 113 / (710 x 1000). */
#define TORQUE_PER_MJ_NUM 3616u    /* 32 x 113 */
#define TORQUE_PER_MJ_DEN 710000u  /* 710 x 1000 */

/* 1/32768 s per 1/1024 s. */
#define TICKS_PER_1024 32u

/* One revolution in the periodic fraction's unit: rpm x 1/32768 s. */
#define REV_UNIT (60ull * RADIANT_PROFILE_ENERGY_HZ)

static bool reached(uint64_t now, uint64_t t)
{
	return now >= t;
}

static uint64_t ms_to_ticks(uint32_t ms)
{
	return ((uint64_t)ms * RADIANT_PROFILE_ENERGY_HZ) / 1000u;
}

static void refresh(struct radiant_sensor_power *p, uint64_t now)
{
	p->deadline = now + p->stale_ticks;
	p->armed = true;
}

/* The interval the accumulator will take: dt clamped so it does not start
 * before the overlap floor. */
static uint32_t clamp_dt(const struct radiant_profile_energy *e, uint64_t end, uint32_t dt)
{
	if (end < e->floor_end) {
		return 0u;
	}
	if ((uint64_t)dt > end - e->floor_end) {
		return (uint32_t)(end - e->floor_end);
	}
	return dt;
}

/* Credit P over (end - dt, end] and copy the legacy pair into page 0x10. */
static int credit(struct radiant_sensor_power *p, uint64_t end, uint32_t dt, uint16_t power_w,
		  uint8_t cadence)
{
	struct radiant_profile_energy_update u = {
		.end = end,
		.dt = clamp_dt(p->cfg.energy, end, dt),
		.power_w = power_w,
	};
	int rc;

	if (end < p->cfg.energy->floor_end) {
		return -ERANGE;
	}
	rc = radiant_profile_energy_update(p->cfg.energy, &u);
	if (rc != 0) {
		return rc;
	}
	if (p->cfg.pw != NULL) {
		radiant_profile_power_event(p->cfg.pw, p->cfg.energy, cadence);
	}
	return 0;
}

int radiant_sensor_power_init(struct radiant_sensor_power *p,
			      const struct radiant_sensor_power_cfg *cfg)
{
	if (p == NULL || cfg == NULL || cfg->energy == NULL || cfg->stale_ms == 0u ||
	    cfg->stale_ms > 60000u) {
		return -EINVAL;
	}
	memset(p, 0, sizeof(*p));
	p->cfg = *cfg;
	p->stale_ticks = ms_to_ticks(cfg->stale_ms);
	p->cal_ticks = ms_to_ticks(cfg->cal_timeout_ms);
	p->cadence = RADIANT_PROFILE_POWER_INVALID_CADENCE;
	return 0;
}

void radiant_sensor_power_set_mode(struct radiant_sensor_power *p,
				   enum radiant_sensor_power_mode mode)
{
	p->cfg.mode = mode;
	p->have_baseline = false;
	p->rev_frac = 0u;
}

/* PERIODIC: whole revolutions the cadence turned over the interval, and the
 * instant of the last one, for the CPS crank data. */
static void synth_crank(struct radiant_sensor_power *p, uint64_t end, uint32_t dt,
			uint8_t cadence)
{
	uint64_t n;

	if (cadence == 0u || cadence == RADIANT_PROFILE_POWER_INVALID_CADENCE) {
		p->rev_frac = 0u;
		return;
	}
	p->rev_frac += (uint64_t)cadence * dt;
	if (p->rev_frac < REV_UNIT) {
		return;
	}
	n = p->rev_frac / REV_UNIT;
	p->rev_frac -= n * REV_UNIT;
	p->crank_revs += (uint32_t)n;
	/* The last crossing was rev_frac / cadence ticks before `end`. */
	p->crank_time_1024 = (uint16_t)((end - p->rev_frac / cadence) / TICKS_PER_1024);
	p->have_crank_event = true;
}

int radiant_sensor_power_update(struct radiant_sensor_power *p,
				const struct radiant_sensor_power_sample *s)
{
	uint32_t dt;
	int rc;

	if (p == NULL || s == NULL) {
		return -EINVAL;
	}
	dt = clamp_dt(p->cfg.energy, s->end, s->dt);
	rc = credit(p, s->end, s->dt, s->power_w, s->cadence_rpm);
	if (rc != 0) {
		return rc;
	}
	p->power_w = s->power_w;
	p->cadence = s->cadence_rpm;
	if (p->cfg.mode == RADIANT_SENSOR_POWER_PERIODIC) {
		synth_crank(p, s->end, dt, s->cadence_rpm);
	}
	refresh(p, s->end);
	return 0;
}

static uint64_t torque_of_mj(uint64_t mj)
{
	return (mj * TORQUE_PER_MJ_NUM) / TORQUE_PER_MJ_DEN;
}

int radiant_sensor_power_revolution(struct radiant_sensor_power *p,
				    const struct radiant_sensor_power_rev *r)
{
	uint16_t period;
	uint64_t mj;
	uint64_t torque;
	uint64_t pw;
	uint32_t cad;
	int rc;

	if (p == NULL || r == NULL || p->cfg.mode != RADIANT_SENSOR_POWER_CRANK) {
		return -EINVAL;
	}
	/* Staleness first, in delivery time: a revolution arriving after the
	 * deadline follows a coast even if no tick ran in between. */
	if (p->armed && reached(r->now, p->deadline)) {
		p->armed = false;
		p->have_baseline = false;
	}
	period = (uint16_t)(r->time_1024 - p->last_time_1024);
	if (!p->have_baseline || period == 0u || period > RADIANT_SENSOR_POWER_REV_MAX_1024 ||
	    (uint64_t)period * TICKS_PER_1024 >= p->stale_ticks) {
		/* A baseline: the revolution's start is unknown. */
		p->have_baseline = true;
		p->last_time_1024 = r->time_1024;
		refresh(p, r->now);
		return 0;
	}

	if (r->by_energy) {
		mj = r->energy_mj;
		torque = torque_of_mj(p->energy_mj_total + mj) - torque_of_mj(p->energy_mj_total);
		p->energy_mj_total += mj;
	} else {
		torque = r->torque_32nm;
		mj = ((uint64_t)r->torque_32nm * TORQUE_PER_MJ_DEN + TORQUE_PER_MJ_NUM / 2u) /
		     TORQUE_PER_MJ_NUM;
	}
	/* P = E / t, t = period / 1024 s; rounded. */
	pw = (mj * 1024u + (uint64_t)period * 500u) / ((uint64_t)period * 1000u);
	if (pw > 0xFFFFu) {
		pw = 0xFFFFu;
	}
	cad = (60u * 1024u + period / 2u) / period;
	if (cad > 254u) {
		cad = 254u;
	}

	rc = credit(p, r->now, (uint32_t)period * TICKS_PER_1024, (uint16_t)pw, (uint8_t)cad);
	if (rc != 0) {
		return rc;
	}
	if (p->cfg.pw != NULL) {
		/* Page 0x12 first, then page 0x10's copy above already went
		 * in: both from the same revolution. */
		radiant_profile_power_torque_event(p->cfg.pw, true, (uint16_t)(period * 2u),
						   (uint16_t)torque);
	}
	p->torque_total += torque;
	p->power_w = (uint16_t)pw;
	p->cadence = (uint8_t)cad;
	p->crank_revs++;
	p->crank_time_1024 = r->time_1024;
	p->have_crank_event = true;
	p->last_time_1024 = r->time_1024;
	refresh(p, r->now);
	return 1;
}

void radiant_sensor_power_crank_baseline(struct radiant_sensor_power *p, uint16_t time_1024,
					 uint64_t now)
{
	p->have_baseline = true;
	p->last_time_1024 = time_1024;
	refresh(p, now);
}

void radiant_sensor_power_set_balance(struct radiant_sensor_power *p, uint8_t percent,
				      bool right)
{
	if (percent > 100u) {
		p->balance_valid = false;
		if (p->cfg.pw != NULL) {
			radiant_profile_power_set_pedal_balance(
				p->cfg.pw, RADIANT_PROFILE_POWER_INVALID_PEDAL_POWER);
		}
		return;
	}
	p->balance_valid = true;
	p->balance_right = right;
	p->balance_pct = percent;
	if (p->cfg.pw != NULL) {
		radiant_profile_power_set_pedal_balance(
			p->cfg.pw, (uint8_t)(percent | (right ? RADIANT_PROFILE_POWER_PEDAL_RIGHT_BIT
							      : 0u)));
	}
}

static bool stale(const struct radiant_sensor_power *p, uint64_t now)
{
	return !p->armed || reached(now, p->deadline);
}

bool radiant_sensor_power_tick(struct radiant_sensor_power *p, uint64_t now)
{
	bool went = false;

	if (p->cal_origin != RADIANT_SENSOR_POWER_CAL_NONE && reached(now, p->cal_deadline)) {
		(void)radiant_sensor_power_cal_cancel(p);
	}
	if (p->armed && reached(now, p->deadline)) {
		p->armed = false;
		p->have_baseline = false;
		p->cadence = RADIANT_PROFILE_POWER_INVALID_CADENCE;
		p->rev_frac = 0u;
		went = true;
	}
	if (!p->armed && p->cfg.mode == RADIANT_SENSOR_POWER_PERIODIC &&
	    p->cfg.energy->started && now > p->cfg.energy->floor_end &&
	    now - p->cfg.energy->floor_end <= UINT32_MAX) {
		/* A silent power-only driver: 0 W over the silence, so ANT+
		 * shows a stopped meter rather than the last power. */
		if (credit(p, now, (uint32_t)(now - p->cfg.energy->floor_end), 0u,
			   RADIANT_PROFILE_POWER_INVALID_CADENCE) == 0) {
			p->power_w = 0u;
		}
	}
	return went;
}

uint16_t radiant_sensor_power_watts(const struct radiant_sensor_power *p, uint64_t now)
{
	return stale(p, now) ? 0u : p->power_w;
}

void radiant_sensor_power_meas(const struct radiant_sensor_power *p, uint64_t now,
			       struct radiant_ble_cps_meas *m)
{
	uint16_t w = radiant_sensor_power_watts(p, now);
	uint32_t revs;
	uint64_t joules;

	memset(m, 0, sizeof(*m));
	m->power_w = (w > RADIANT_SENSOR_POWER_BLE_MAX_W) ? RADIANT_SENSOR_POWER_BLE_MAX_W
							   : (int16_t)w;
	if (p->balance_valid) {
		m->balance_present = true;
		/* CPS states the reference pedal's share in 1/2 %: with the
		 * right pedal known, the reference is the left one. */
		m->balance_left_ref = p->balance_right;
		m->balance_half_pct = (uint8_t)(2u * (p->balance_right ? 100u - p->balance_pct
								       : p->balance_pct));
	}
	if (p->cfg.mode == RADIANT_SENSOR_POWER_CRANK) {
		m->torque_present = true;
		m->torque_crank_source = true;
		m->acc_torque_32nm = (uint16_t)p->torque_total;
	}
	radiant_sensor_power_lifetime(p, &revs, &joules);
	m->crank_present = true;
	m->crank_revs = (uint16_t)revs;
	m->crank_time_1024 = p->crank_time_1024;
	m->energy_present = true;
	m->energy_kj = (uint16_t)(joules / 1000u);
}

bool radiant_sensor_power_ble_step(struct radiant_sensor_power *p, uint64_t now,
				   bool subscribed, struct radiant_ble_cps_meas *m)
{
	uint64_t period = ms_to_ticks(RADIANT_SENSOR_POWER_NOTIFY_MS);

	if (!subscribed) {
		p->notifying = false;
		return false;
	}
	if (!p->notifying) {
		p->notifying = true;
		p->next_notify = now + period;
	} else if (!reached(now, p->next_notify)) {
		return false;
	} else {
		/* Accumulate the period (1 Hz on average on any tick), re-anchor
		 * only after falling a whole period behind. */
		p->next_notify += period;
		if (reached(now, p->next_notify)) {
			p->next_notify = now + period;
		}
	}
	radiant_sensor_power_meas(p, now, m);
	return true;
}

void radiant_sensor_power_lifetime(const struct radiant_sensor_power *p, uint32_t *crank_revs,
				   uint64_t *energy_j)
{
	if (crank_revs != NULL) {
		*crank_revs = p->crank_revs;
	}
	if (energy_j != NULL) {
		*energy_j = p->energy_base_j + radiant_profile_energy_joules(p->cfg.energy);
	}
}

void radiant_sensor_power_restore(struct radiant_sensor_power *p, uint32_t crank_revs,
				  uint64_t energy_j)
{
	uint32_t boot = radiant_profile_energy_joules(p->cfg.energy);

	p->crank_revs = crank_revs;
	/* The accumulator counts this boot; the base is what came before. */
	p->energy_base_j = energy_j >= boot ? energy_j - boot : 0u;
}

/* ── The calibration seam ───────────────────────────────────────────────── */

bool radiant_sensor_power_cal_busy(const struct radiant_sensor_power *p)
{
	return p->cal_origin != RADIANT_SENSOR_POWER_CAL_NONE;
}

/* Start the driver for `origin`. On a driver error the request is dropped
 * and the error returned; the caller answers its own radio. */
static int cal_start(struct radiant_sensor_power *p, enum radiant_sensor_power_origin origin,
		     uint64_t now)
{
	uint32_t token;
	int rc;

	if (p->cfg.driver.zero_offset == NULL) {
		return -ENOTSUP;
	}
	p->cal_token++;
	if (p->cal_token == 0u) {
		p->cal_token = 1u;
	}
	token = p->cal_token;
	p->cal_origin = origin;
	p->cal_deadline = now + p->cal_ticks;
	rc = p->cfg.driver.zero_offset(p->cfg.driver.user, token);
	if (rc != 0 && p->cal_origin == origin && p->cal_token == token) {
		p->cal_origin = RADIANT_SENSOR_POWER_CAL_NONE;
		return rc;
	}
	return 0;
}

int radiant_sensor_power_ant_cal(struct radiant_sensor_power *p, const uint8_t *body,
				 uint64_t now)
{
	uint8_t cal_id;
	uint8_t auto_zero;
	int rc;

	if (p == NULL || p->cfg.pw == NULL ||
	    radiant_profile_power_decode_cal_request(body, &cal_id, &auto_zero) != 0 ||
	    (cal_id != RADIANT_PROFILE_POWER_CAL_MANUAL_ZERO &&
	     cal_id != RADIANT_PROFILE_POWER_CAL_AUTO_ZERO_CFG)) {
		return -EINVAL;
	}
	if (radiant_profile_power_cal_request(p->cfg.pw) != 0) {
		return -EALREADY; /* the display repeating a request in service */
	}
	if (cal_id == RADIANT_PROFILE_POWER_CAL_AUTO_ZERO_CFG) {
		rc = -ENOTSUP;
	} else if (radiant_sensor_power_cal_busy(p)) {
		rc = -EBUSY;
	} else {
		rc = cal_start(p, RADIANT_SENSOR_POWER_CAL_ANT, now);
		if (rc == 0) {
			return 0;
		}
	}
	(void)radiant_profile_power_cal_respond(p->cfg.pw, false,
						RADIANT_PROFILE_POWER_AUTO_ZERO_NONE, 0);
	return rc;
}

int radiant_sensor_power_ble_cal(struct radiant_sensor_power *p, uint64_t now)
{
	if (p == NULL) {
		return -EINVAL;
	}
	if (p->cfg.ble_cal_done == NULL) {
		return -ENOTSUP;
	}
	if (radiant_sensor_power_cal_busy(p)) {
		return -EBUSY;
	}
	return cal_start(p, RADIANT_SENSOR_POWER_CAL_BLE, now);
}

static enum radiant_sensor_power_origin cal_finish(struct radiant_sensor_power *p, bool success,
						    int16_t offset)
{
	enum radiant_sensor_power_origin origin = p->cal_origin;

	if (origin == RADIANT_SENSOR_POWER_CAL_NONE) {
		return origin;
	}
	p->cal_origin = RADIANT_SENSOR_POWER_CAL_NONE;
	if (success) {
		p->last_offset = offset;
		p->cals++;
	}
	if (origin == RADIANT_SENSOR_POWER_CAL_ANT && p->cfg.pw != NULL) {
		(void)radiant_profile_power_cal_respond(p->cfg.pw, success,
							RADIANT_PROFILE_POWER_AUTO_ZERO_NONE,
							success ? offset : 0);
	} else if (origin == RADIANT_SENSOR_POWER_CAL_BLE && p->cfg.ble_cal_done != NULL) {
		p->cfg.ble_cal_done(success, offset, p->cfg.ble_user);
	}
	return origin;
}

enum radiant_sensor_power_origin radiant_sensor_power_cal_result(struct radiant_sensor_power *p,
								 uint32_t token, bool success,
								 int16_t offset)
{
	/* A stale token: that request was already failed (timeout, cancel), and
	 * the slot may now be another radio's - never hand it this result. */
	if (p->cal_origin == RADIANT_SENSOR_POWER_CAL_NONE || token != p->cal_token) {
		return RADIANT_SENSOR_POWER_CAL_NONE;
	}
	return cal_finish(p, success, offset);
}

enum radiant_sensor_power_origin radiant_sensor_power_cal_cancel(struct radiant_sensor_power *p)
{
	return cal_finish(p, false, 0);
}
