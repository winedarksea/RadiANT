/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sensor_power: the same driver reports produce consistent ANT+
 * Bicycle Power pages (the real master, radiant_profile_power.c) and CPS
 * Measurements; counter rollover; staleness; the lifetime counters; and the
 * one calibration seam reached from either radio, with the result going back
 * to whichever asked.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_sensor_power.h>

#define HZ    RADIANT_PROFILE_ENERGY_HZ
#define MS(x) ((uint64_t)(x) * HZ / 1000u)

static struct radiant_profile_power pw;
static struct radiant_profile_energy energy;
static struct radiant_sensor_power sp;

/* The fake driver and BLE side. */
static int zero_calls;
static int zero_rc;
static bool zero_sync;      /* answer from inside the hook */
static int16_t zero_offset_val;
static uint32_t zero_token; /* the token the hook was last given */
static int ble_calls;
static bool ble_success;
static int16_t ble_offset;

static int fake_zero(void *user, uint32_t token)
{
	ARG_UNUSED(user);
	zero_calls++;
	zero_token = token;
	if (zero_rc != 0) {
		return zero_rc;
	}
	if (zero_sync) {
		(void)radiant_sensor_power_cal_result(&sp, token, true, zero_offset_val);
	}
	return 0;
}

static void fake_ble_done(bool success, int16_t raw_offset, void *user)
{
	ARG_UNUSED(user);
	ble_calls++;
	ble_success = success;
	ble_offset = raw_offset;
}

static void setup_mode(enum radiant_sensor_power_mode mode)
{
	struct radiant_profile_power_cfg pcfg;
	struct radiant_sensor_power_cfg cfg;

	memset(&pcfg, 0, sizeof(pcfg));
	if (mode == RADIANT_SENSOR_POWER_PERIODIC) {
		pcfg.pages[0] = RADIANT_PROFILE_POWER_PAGE_STANDARD;
		pcfg.n_pages = 1u;
	} else {
		pcfg.pages[0] = RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE;
		pcfg.pages[1] = RADIANT_PROFILE_POWER_PAGE_STANDARD;
		pcfg.n_pages = 2u;
	}
	zassert_ok(radiant_profile_power_init(&pw, &pcfg));
	radiant_profile_energy_init(&energy);
	zassert_ok(radiant_profile_energy_start(&energy, 0u));

	memset(&cfg, 0, sizeof(cfg));
	cfg.pw = &pw;
	cfg.energy = &energy;
	cfg.mode = mode;
	cfg.stale_ms = 3000u;
	cfg.cal_timeout_ms = 10000u;
	cfg.driver.zero_offset = fake_zero;
	cfg.ble_cal_done = fake_ble_done;
	zassert_ok(radiant_sensor_power_init(&sp, &cfg));

	zero_calls = 0;
	zero_rc = 0;
	zero_sync = false;
	zero_offset_val = 0;
	zero_token = 0;
	ble_calls = 0;
	ble_success = false;
	ble_offset = 0;
}

static int rev_torque(uint64_t now, uint16_t t1024, uint16_t torque)
{
	struct radiant_sensor_power_rev r = { .now = now, .time_1024 = t1024,
					      .torque_32nm = torque };

	return radiant_sensor_power_revolution(&sp, &r);
}

static int rev_energy(uint64_t now, uint16_t t1024, uint32_t mj)
{
	struct radiant_sensor_power_rev r = { .now = now, .time_1024 = t1024, .by_energy = true,
					      .energy_mj = mj };

	return radiant_sensor_power_revolution(&sp, &r);
}

static int upd(uint64_t end, uint32_t dt, uint16_t w, uint8_t cad)
{
	struct radiant_sensor_power_sample s = { .end = end, .dt = dt, .power_w = w,
						 .cadence_rpm = cad };

	return radiant_sensor_power_update(&sp, &s);
}

ZTEST(sensor_power, test_init_rejects)
{
	struct radiant_sensor_power_cfg cfg = { .energy = &energy, .stale_ms = 0u };

	zassert_equal(radiant_sensor_power_init(&sp, &cfg), -EINVAL);
	cfg.stale_ms = 60001u;
	zassert_equal(radiant_sensor_power_init(&sp, &cfg), -EINVAL);
	cfg.stale_ms = 1000u;
	cfg.energy = NULL;
	zassert_equal(radiant_sensor_power_init(&sp, &cfg), -EINVAL);
	zassert_equal(radiant_sensor_power_init(NULL, &cfg), -EINVAL);
}

ZTEST(sensor_power, test_periodic_feeds_page_0x10_and_cps)
{
	struct radiant_ble_cps_meas m;

	setup_mode(RADIANT_SENSOR_POWER_PERIODIC);
	zassert_ok(upd(MS(250), (uint32_t)MS(250), 200u, 90u));
	zassert_equal(pw.event_count, 1u);
	zassert_equal(pw.inst_power, 200u);
	zassert_equal(pw.acc_power, 200u);
	zassert_equal(pw.cadence, 90u);
	zassert_equal(radiant_profile_energy_joules(&energy), 50u);

	radiant_sensor_power_meas(&sp, MS(300), &m);
	zassert_equal(m.power_w, (int16_t)pw.inst_power, "one report, one power on both radios");
	zassert_true(m.energy_present);
	zassert_equal(m.energy_kj, 0u);
	zassert_true(m.crank_present);
	zassert_false(m.torque_present, "no torque from a power-only report");
}

ZTEST(sensor_power, test_periodic_synthesises_crank_data)
{
	struct radiant_ble_cps_meas m;

	setup_mode(RADIANT_SENSOR_POWER_PERIODIC);
	/* 90 rpm for 4 s in 250 ms reports: exactly 6 revolutions, the last
	 * one at 4.000 s = 4096/1024. */
	for (uint32_t i = 1u; i <= 16u; i++) {
		zassert_ok(upd(MS(250) * i, (uint32_t)MS(250), 150u, 90u));
	}
	radiant_sensor_power_meas(&sp, MS(4000), &m);
	zassert_equal(m.crank_revs, 6u);
	zassert_equal(m.crank_time_1024, 4096u);
	zassert_equal(m.energy_kj, 0u); /* 600 J */
	zassert_equal(radiant_profile_energy_joules(&energy), 600u);

	/* Cadence 0: no further revolutions. */
	zassert_ok(upd(MS(5000), (uint32_t)MS(1000), 0u, 0u));
	radiant_sensor_power_meas(&sp, MS(5000), &m);
	zassert_equal(m.crank_revs, 6u);
	zassert_equal(m.power_w, 0);
}

ZTEST(sensor_power, test_crank_torque_revolution)
{
	struct radiant_ble_cps_meas m;

	setup_mode(RADIANT_SENSOR_POWER_CRANK);
	zassert_equal(rev_torque(MS(100), 1000u, 679u), 0, "the first is a baseline");
	zassert_equal(pw.crank.event_count, 0u);
	zassert_equal(pw.event_count, 0u);

	/* 683/1024 s (~90 rpm), 679/32 N.m: 200 W. */
	zassert_equal(rev_torque(MS(100) + 683u * 32u, 1683u, 679u), 1);
	zassert_equal(pw.crank.event_count, 1u);
	zassert_equal(pw.crank.ticks, 1u);
	zassert_equal(pw.crank.acc_period, 1366u, "1/2048 s");
	zassert_equal(pw.crank.acc_torque, 679u);
	zassert_equal(pw.event_count, 1u);
	zassert_equal(pw.inst_power, 200u);
	zassert_equal(pw.cadence, 90u);

	radiant_sensor_power_meas(&sp, MS(1000), &m);
	zassert_equal(m.power_w, 200);
	zassert_true(m.crank_present);
	zassert_equal(m.crank_revs, 1u);
	zassert_equal(m.crank_time_1024, 1683u);
	zassert_true(m.torque_present);
	zassert_true(m.torque_crank_source);
	zassert_equal(m.acc_torque_32nm, pw.crank.acc_torque, "one torque total for both");
}

ZTEST(sensor_power, test_crank_energy_torque_does_not_drift)
{
	uint64_t now = 0u;
	uint16_t t = 0u;
	struct radiant_ble_cps_meas m;

	setup_mode(RADIANT_SENSOR_POWER_CRANK);
	zassert_equal(rev_energy(now, t, 0u), 0);
	/* 1000 revolutions of 100 J each, 2/3 s apart (683/1024): the torque is
	 * 509.2958 units each, so per-revolution rounding would lose 295. */
	for (int i = 0; i < 1000; i++) {
		now += 683u * 32u;
		t = (uint16_t)(t + 683u);
		zassert_equal(rev_energy(now, t, 100000u), 1);
	}
	zassert_equal(pw.crank.acc_torque, (uint16_t)509295u);
	radiant_sensor_power_meas(&sp, now, &m);
	zassert_equal(m.acc_torque_32nm, (uint16_t)509295u);
	zassert_equal(m.crank_revs, 1000u);
	/* 100 J over 683/1024 s = 149.93 W, credited at 150 W x the period. */
	zassert_equal(pw.inst_power, 150u);
	zassert_equal(radiant_profile_energy_joules(&energy),
		      (uint32_t)((150ull * 683u * 32u * 1000u) / HZ));
}

ZTEST(sensor_power, test_coast_is_a_new_baseline)
{
	setup_mode(RADIANT_SENSOR_POWER_CRANK);
	zassert_equal(rev_torque(0u, 0u, 500u), 0);
	zassert_equal(rev_torque(683u * 32u, 683u, 500u), 1);
	/* Four seconds later (beyond the 3 s stale limit): a baseline, no
	 * event, ANT+ pages left to repeat. */
	zassert_equal(rev_torque(683u * 32u + MS(4000), 683u + 4096u, 500u), 0);
	zassert_equal(pw.crank.event_count, 1u);
	zassert_equal(pw.event_count, 1u);
	/* And the next revolution counts again. */
	zassert_equal(rev_torque(683u * 64u + MS(4000), 683u * 2u + 4096u, 500u), 1);
	zassert_equal(pw.crank.event_count, 2u);
}

ZTEST(sensor_power, test_explicit_baseline)
{
	setup_mode(RADIANT_SENSOR_POWER_CRANK);
	zassert_equal(rev_torque(0u, 0u, 500u), 0);
	zassert_equal(rev_torque(683u * 32u, 683u, 500u), 1);
	/* A one-second coast, then the driver says where the next stroke
	 * starts: the coast is not a revolution. */
	radiant_sensor_power_crank_baseline(&sp, 683u + 1707u, 683u * 32u + MS(1667));
	zassert_equal(pw.crank.event_count, 1u);
	zassert_equal(rev_torque(683u * 32u + MS(1667) + 683u * 32u, 683u * 2u + 1707u, 500u),
		      1);
	zassert_equal(pw.crank.acc_period, 2u * 1366u, "the coast is in no period");
}

ZTEST(sensor_power, test_long_revolution_is_a_coast)
{
	setup_mode(RADIANT_SENSOR_POWER_CRANK);
	zassert_equal(rev_torque(0u, 0u, 500u), 0);
	/* A 3.5 s period, delivered promptly (no tick ran): beyond stale_ms. */
	zassert_equal(rev_torque(MS(2900), 3584u, 500u), 0);
	zassert_equal(pw.crank.event_count, 0u);
	zassert_equal(rev_torque(MS(2900) + 683u * 32u, 3584u + 683u, 500u), 1);
}

ZTEST(sensor_power, test_stale_crank_reads_zero)
{
	struct radiant_ble_cps_meas m;

	setup_mode(RADIANT_SENSOR_POWER_CRANK);
	zassert_equal(rev_torque(0u, 0u, 679u), 0);
	zassert_equal(rev_torque(683u * 32u, 683u, 679u), 1);
	zassert_false(radiant_sensor_power_tick(&sp, MS(2000)));
	zassert_equal(radiant_sensor_power_watts(&sp, MS(2000)), 200u);
	zassert_true(radiant_sensor_power_tick(&sp, 683u * 32u + MS(3000)));
	zassert_equal(radiant_sensor_power_watts(&sp, 683u * 32u + MS(3000)), 0u);
	radiant_sensor_power_meas(&sp, 683u * 32u + MS(3000), &m);
	zassert_equal(m.power_w, 0);
	zassert_equal(m.crank_revs, 1u, "a coast keeps the count");
	/* Crank mode posts nothing to ANT+ when stale: the pages repeat. */
	zassert_equal(pw.event_count, 1u);
}

ZTEST(sensor_power, test_stale_periodic_posts_zero_watts)
{
	uint8_t events;

	setup_mode(RADIANT_SENSOR_POWER_PERIODIC);
	zassert_ok(upd(MS(250), (uint32_t)MS(250), 300u, 85u));
	events = pw.event_count;
	zassert_false(radiant_sensor_power_tick(&sp, MS(1000)));
	zassert_equal(pw.event_count, events, "nothing while fresh");
	zassert_true(radiant_sensor_power_tick(&sp, MS(3250)));
	zassert_equal(pw.inst_power, 0u);
	zassert_equal(pw.cadence, RADIANT_PROFILE_POWER_INVALID_CADENCE);
	zassert_equal(pw.event_count, (uint8_t)(events + 1u), "a stopped meter still updates");
	zassert_false(radiant_sensor_power_tick(&sp, MS(3500)));
	zassert_equal(pw.event_count, (uint8_t)(events + 2u));
	/* 0 W credits nothing. */
	zassert_equal(radiant_profile_energy_joules(&energy), 75u);
	/* A fresh report resumes, the overlap clamped. */
	zassert_ok(upd(MS(3600), (uint32_t)MS(1000), 100u, 80u));
	zassert_equal(pw.inst_power, 100u);
}

ZTEST(sensor_power, test_counter_rollover_and_lifetime)
{
	struct radiant_ble_cps_meas m;
	uint32_t revs;
	uint64_t joules;

	setup_mode(RADIANT_SENSOR_POWER_CRANK);
	radiant_sensor_power_restore(&sp, 0xFFFFu, 65535999u);
	radiant_sensor_power_meas(&sp, 0u, &m);
	zassert_equal(m.crank_revs, 0xFFFFu);
	zassert_equal(m.energy_kj, 65535u);

	zassert_equal(rev_energy(0u, 0xFF00u, 0u), 0);
	/* Wraps in the event time too: 0xFF00 + 683. */
	zassert_equal(rev_energy(683u * 32u, (uint16_t)(0xFF00u + 683u), 100000u), 1);
	radiant_sensor_power_meas(&sp, 683u * 32u, &m);
	zassert_equal(m.crank_revs, 0u, "UINT16 crank revolutions wrap");
	zassert_equal(m.crank_time_1024, (uint16_t)(0xFF00u + 683u));
	zassert_equal(m.energy_kj, 0u, "kJ modulo 65536");
	radiant_sensor_power_lifetime(&sp, &revs, &joules);
	zassert_equal(revs, 0x10000u, "the lifetime count does not");
	zassert_equal(joules, 65535999u + radiant_profile_energy_joules(&energy));
}

ZTEST(sensor_power, test_restore_after_riding)
{
	uint64_t joules;

	setup_mode(RADIANT_SENSOR_POWER_PERIODIC);
	zassert_ok(upd(MS(1000), (uint32_t)MS(1000), 400u, 90u));
	radiant_sensor_power_restore(&sp, 10u, 5000u);
	radiant_sensor_power_lifetime(&sp, NULL, &joules);
	zassert_equal(joules, 5000u, "restore states the lifetime total now");
	zassert_ok(upd(MS(2000), (uint32_t)MS(1000), 400u, 90u));
	radiant_sensor_power_lifetime(&sp, NULL, &joules);
	zassert_equal(joules, 5400u);
}

ZTEST(sensor_power, test_balance_both_radios)
{
	struct radiant_ble_cps_meas m;

	setup_mode(RADIANT_SENSOR_POWER_PERIODIC);
	radiant_sensor_power_set_balance(&sp, 40u, true);
	zassert_equal(pw.pedal_power, 0x80u | 40u);
	radiant_sensor_power_meas(&sp, 0u, &m);
	zassert_true(m.balance_present);
	zassert_true(m.balance_left_ref);
	zassert_equal(m.balance_half_pct, 120u, "left = 60 %");

	radiant_sensor_power_set_balance(&sp, 50u, false);
	zassert_equal(pw.pedal_power, 50u);
	radiant_sensor_power_meas(&sp, 0u, &m);
	zassert_false(m.balance_left_ref);
	zassert_equal(m.balance_half_pct, 100u);

	radiant_sensor_power_set_balance(&sp, 0xFFu, false);
	zassert_equal(pw.pedal_power, RADIANT_PROFILE_POWER_INVALID_PEDAL_POWER);
	radiant_sensor_power_meas(&sp, 0u, &m);
	zassert_false(m.balance_present);
}

ZTEST(sensor_power, test_ble_step_is_1hz)
{
	struct radiant_ble_cps_meas m;
	int due = 0;

	setup_mode(RADIANT_SENSOR_POWER_PERIODIC);
	zassert_false(radiant_sensor_power_ble_step(&sp, 0u, false, &m));
	zassert_true(radiant_sensor_power_ble_step(&sp, 0u, true, &m), "at once on subscribe");
	for (uint32_t t = 1u; t <= 100u; t++) {
		if (radiant_sensor_power_ble_step(&sp, (uint64_t)t * HZ / 10u, true, &m)) {
			due++;
		}
	}
	zassert_equal(due, 10, "10 s at a 100 ms tick");
}

/* ── The calibration seam ───────────────────────────────────────────────── */

static const uint8_t manual_zero[8] = { 0x01, 0xAA, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
static const uint8_t auto_zero_cfg[8] = { 0x01, 0xAB, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static void expect_ant_response(bool success, int16_t data)
{
	uint8_t want[8];

	zassert_ok(radiant_profile_power_encode_cal_response(
		success, RADIANT_PROFILE_POWER_AUTO_ZERO_NONE, data, want));
	zassert_true(pw.cal_ready, "a page 0x01 response is queued");
	zassert_mem_equal(pw.cal_body, want, 8u);
}

ZTEST(sensor_power, test_cal_from_ant_returns_to_ant)
{
	setup_mode(RADIANT_SENSOR_POWER_PERIODIC);
	zassert_ok(radiant_sensor_power_ant_cal(&sp, manual_zero, 0u));
	zassert_equal(zero_calls, 1);
	zassert_true(radiant_sensor_power_cal_busy(&sp));
	zassert_false(pw.cal_ready, "no response before the result");
	zassert_equal(radiant_sensor_power_ant_cal(&sp, manual_zero, 0u), -EALREADY,
		      "a repeat of the request in service");
	zassert_equal(radiant_sensor_power_ble_cal(&sp, 0u), -EBUSY, "one at a time");
	zassert_equal(zero_calls, 1);

	zassert_equal(radiant_sensor_power_cal_result(&sp, zero_token, true, -7), RADIANT_SENSOR_POWER_CAL_ANT);
	expect_ant_response(true, -7);
	zassert_equal(ble_calls, 0, "the BLE side never hears of it");
	zassert_false(radiant_sensor_power_cal_busy(&sp));
	zassert_equal(radiant_sensor_power_cal_result(&sp, zero_token, true, 1), RADIANT_SENSOR_POWER_CAL_NONE);
}

ZTEST(sensor_power, test_cal_from_ble_returns_to_ble)
{
	setup_mode(RADIANT_SENSOR_POWER_PERIODIC);
	zassert_ok(radiant_sensor_power_ble_cal(&sp, 0u));
	zassert_equal(zero_calls, 1);
	/* ANT+ asks meanwhile: refused with a failure response. */
	zassert_equal(radiant_sensor_power_ant_cal(&sp, manual_zero, 0u), -EBUSY);
	expect_ant_response(false, 0);
	zassert_equal(zero_calls, 1);

	zassert_equal(radiant_sensor_power_cal_result(&sp, zero_token, true, 321),
		      RADIANT_SENSOR_POWER_CAL_BLE);
	zassert_equal(ble_calls, 1);
	zassert_true(ble_success);
	zassert_equal(ble_offset, 321);
	zassert_equal(sp.last_offset, 321);
}

ZTEST(sensor_power, test_cal_sync_driver)
{
	setup_mode(RADIANT_SENSOR_POWER_PERIODIC);
	zero_sync = true;
	zero_offset_val = 42;
	zassert_ok(radiant_sensor_power_ble_cal(&sp, 0u));
	zassert_equal(ble_calls, 1, "answered from inside the hook, once");
	zassert_equal(ble_offset, 42);
	zassert_false(radiant_sensor_power_cal_busy(&sp));

	zassert_ok(radiant_sensor_power_ant_cal(&sp, manual_zero, 0u));
	expect_ant_response(true, 42);
	zassert_equal(ble_calls, 1);
}

ZTEST(sensor_power, test_cal_driver_error)
{
	setup_mode(RADIANT_SENSOR_POWER_PERIODIC);
	zero_rc = -EIO;
	zassert_equal(radiant_sensor_power_ble_cal(&sp, 0u), -EIO);
	zassert_equal(ble_calls, 0, "the caller answers its own Control Point");
	zassert_false(radiant_sensor_power_cal_busy(&sp));
	zassert_equal(radiant_sensor_power_ant_cal(&sp, manual_zero, 0u), -EIO);
	expect_ant_response(false, 0);
}

ZTEST(sensor_power, test_cal_auto_zero_refused)
{
	setup_mode(RADIANT_SENSOR_POWER_PERIODIC);
	zassert_equal(radiant_sensor_power_ant_cal(&sp, auto_zero_cfg, 0u), -ENOTSUP);
	expect_ant_response(false, 0);
	zassert_equal(zero_calls, 0);
	zassert_equal(radiant_sensor_power_ant_cal(&sp, NULL, 0u), -EINVAL);
}

ZTEST(sensor_power, test_cal_timeout_fails_to_origin)
{
	setup_mode(RADIANT_SENSOR_POWER_PERIODIC);
	zassert_ok(radiant_sensor_power_ble_cal(&sp, MS(100)));
	(void)radiant_sensor_power_tick(&sp, MS(100) + MS(9999));
	zassert_equal(ble_calls, 0);
	(void)radiant_sensor_power_tick(&sp, MS(100) + MS(10000));
	zassert_equal(ble_calls, 1);
	zassert_false(ble_success);
	zassert_false(radiant_sensor_power_cal_busy(&sp));
	/* A late driver answer is ignored. */
	zassert_equal(radiant_sensor_power_cal_result(&sp, zero_token, true, 5), RADIANT_SENSOR_POWER_CAL_NONE);
	zassert_equal(ble_calls, 1);
}

ZTEST(sensor_power, test_cal_late_result_not_routed_to_newer_request)
{
	uint32_t ant_token;

	setup_mode(RADIANT_SENSOR_POWER_PERIODIC);
	/* ANT+ starts one; the driver goes quiet; the timeout fails it to ANT+. */
	zassert_ok(radiant_sensor_power_ant_cal(&sp, manual_zero, 0u));
	ant_token = zero_token;
	(void)radiant_sensor_power_tick(&sp, MS(10000));
	expect_ant_response(false, 0);
	zassert_false(radiant_sensor_power_cal_busy(&sp));

	/* BLE starts a new one; then the ANT+ request's answer arrives late. */
	zassert_ok(radiant_sensor_power_ble_cal(&sp, MS(10001)));
	zassert_not_equal(zero_token, ant_token, "each request has its own token");
	zassert_equal(radiant_sensor_power_cal_result(&sp, ant_token, true, 99),
		      RADIANT_SENSOR_POWER_CAL_NONE, "a stale token is dropped");
	zassert_equal(ble_calls, 0, "BLE never hears the ANT+ request's result");
	zassert_true(radiant_sensor_power_cal_busy(&sp), "the BLE request still waits");
	zassert_equal(sp.last_offset, 0);

	/* Its own answer still lands. */
	zassert_equal(radiant_sensor_power_cal_result(&sp, zero_token, true, 12),
		      RADIANT_SENSOR_POWER_CAL_BLE);
	zassert_equal(ble_calls, 1);
	zassert_true(ble_success);
	zassert_equal(ble_offset, 12);
}

ZTEST(sensor_power, test_cal_cancel_fails_to_origin)
{
	uint32_t t;

	setup_mode(RADIANT_SENSOR_POWER_PERIODIC);
	zassert_equal(radiant_sensor_power_cal_cancel(&sp), RADIANT_SENSOR_POWER_CAL_NONE);
	zassert_ok(radiant_sensor_power_ble_cal(&sp, 0u));
	t = zero_token;
	zassert_equal(radiant_sensor_power_cal_cancel(&sp), RADIANT_SENSOR_POWER_CAL_BLE);
	zassert_equal(ble_calls, 1);
	zassert_false(ble_success, "cancelled = failed, to the radio that asked");
	zassert_false(radiant_sensor_power_cal_busy(&sp), "the slot is free again");
	zassert_equal(radiant_sensor_power_cal_result(&sp, t, true, 3),
		      RADIANT_SENSOR_POWER_CAL_NONE, "the cancelled token is stale");
	zassert_ok(radiant_sensor_power_ant_cal(&sp, manual_zero, 0u));
	zassert_true(radiant_sensor_power_cal_busy(&sp));
}

ZTEST(sensor_power, test_lifetime_energy_past_4gj)
{
	struct radiant_ble_cps_meas m;
	uint64_t joules;
	uint64_t base = 0xFFFFFF00ull; /* 256 J short of 2^32 */

	setup_mode(RADIANT_SENSOR_POWER_PERIODIC);
	radiant_sensor_power_restore(&sp, 0u, base);
	zassert_ok(upd(MS(1000), (uint32_t)MS(1000), 400u, 90u));
	radiant_sensor_power_lifetime(&sp, NULL, &joules);
	zassert_equal(joules, base + 400u, "no wrap at 2^32 J");
	radiant_sensor_power_meas(&sp, MS(1000), &m);
	zassert_equal(m.energy_kj, (uint16_t)((base + 400u) / 1000u),
		      "only the kJ field wraps, modulo 65536 kJ");
}

ZTEST(sensor_power, test_cal_without_hook)
{
	setup_mode(RADIANT_SENSOR_POWER_PERIODIC);
	sp.cfg.driver.zero_offset = NULL;
	zassert_equal(radiant_sensor_power_ble_cal(&sp, 0u), -ENOTSUP);
	sp.cfg.driver.zero_offset = fake_zero;
	sp.cfg.ble_cal_done = NULL;
	zassert_equal(radiant_sensor_power_ble_cal(&sp, 0u), -ENOTSUP);
}

ZTEST_SUITE(sensor_power, NULL, NULL, NULL, NULL, NULL);
