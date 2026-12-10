/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * radiant_sensor_csc, the speed/cadence publisher: both accumulators and their
 * wrap, Set Cumulative Value (BLE only, the ANT+ delta stays sane), the 1 Hz
 * BLE cadence, and the same driver events producing consistent ANT+ pages
 * (through radiant_profile_bsc_tx and the receive-side calculator) and CSC
 * Measurements.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_cscs.h>
#include <radiant/radiant_profile_bsc.h>
#include <radiant/radiant_profile_bsc_tx.h>
#include <radiant/radiant_sensor_csc.h>

static struct radiant_sensor_csc p;

static void csc_reset(void *f)
{
	ARG_UNUSED(f);
	radiant_sensor_csc_init(&p, true, true);
}

ZTEST_SUITE(radiant_sensor_csc, NULL, NULL, csc_reset, NULL, NULL);

ZTEST(radiant_sensor_csc, test_events_feed_both_views)
{
	struct radiant_profile_bsc_event w, c;
	struct radiant_ble_cscs_meas m;

	zassert_ok(radiant_sensor_csc_wheel(&p, 1, 1000));
	zassert_ok(radiant_sensor_csc_wheel(&p, 2, 2000)); /* coalesced: 2 revs */
	zassert_ok(radiant_sensor_csc_crank(&p, 1, 1500));

	radiant_sensor_csc_bsc_wheel(&p, &w);
	radiant_sensor_csc_bsc_crank(&p, &c);
	radiant_sensor_csc_meas(&p, &m);
	zassert_equal(w.revs, 3);
	zassert_equal(w.time_1024, 2000);
	zassert_equal(c.revs, 1);
	zassert_equal(c.time_1024, 1500);
	zassert_true(m.wheel_present && m.crank_present);
	zassert_equal(m.wheel_revs, 3);
	zassert_equal(m.wheel_time_1024, 2000);
	zassert_equal(m.crank_revs, 1);
	zassert_equal(m.crank_time_1024, 1500);
}

ZTEST(radiant_sensor_csc, test_zero_revs_changes_nothing)
{
	struct radiant_ble_cscs_meas m;

	zassert_ok(radiant_sensor_csc_wheel(&p, 1, 100));
	zassert_ok(radiant_sensor_csc_wheel(&p, 0, 999));
	zassert_ok(radiant_sensor_csc_crank(&p, 0, 999));
	radiant_sensor_csc_meas(&p, &m);
	zassert_equal(m.wheel_time_1024, 100);
	zassert_equal(m.crank_time_1024, 0);
}

ZTEST(radiant_sensor_csc, test_capabilities)
{
	struct radiant_ble_cscs_meas m;

	radiant_sensor_csc_init(&p, false, true);
	zassert_equal(radiant_sensor_csc_wheel(&p, 1, 1), -ENOTSUP);
	zassert_equal(radiant_sensor_csc_set_cumulative(&p, 5), -ENOTSUP);
	zassert_ok(radiant_sensor_csc_crank(&p, 1, 1));
	radiant_sensor_csc_meas(&p, &m);
	zassert_false(m.wheel_present);
	zassert_true(m.crank_present);

	radiant_sensor_csc_init(&p, true, false);
	zassert_equal(radiant_sensor_csc_crank(&p, 1, 1), -ENOTSUP);
	zassert_equal(radiant_sensor_csc_wheel(NULL, 1, 1), -EINVAL);
}

ZTEST(radiant_sensor_csc, test_counter_rollover)
{
	struct radiant_profile_bsc_event w;
	struct radiant_ble_cscs_meas m;

	zassert_ok(radiant_sensor_csc_set_cumulative(&p, 0xFFFFFFFEu));
	for (int i = 0; i < 70000; i += 1000) {
		zassert_ok(radiant_sensor_csc_wheel(&p, 1000, (uint16_t)i));
		zassert_ok(radiant_sensor_csc_crank(&p, 1000, (uint16_t)i));
	}
	radiant_sensor_csc_meas(&p, &m);
	radiant_sensor_csc_bsc_wheel(&p, &w);
	/* 70 000 revolutions: u32 wrapped from 0xFFFFFFFE, u16s wrapped. */
	zassert_equal(m.wheel_revs, 70000u - 2u);
	zassert_equal(w.revs, (uint16_t)70000u);
	zassert_equal(m.crank_revs, (uint16_t)70000u);
}

ZTEST(radiant_sensor_csc, test_set_cumulative_is_ble_only)
{
	struct radiant_profile_bsc_event before, after;
	struct radiant_ble_cscs_meas m;

	zassert_ok(radiant_sensor_csc_wheel(&p, 10, 1024));
	radiant_sensor_csc_bsc_wheel(&p, &before);

	/* Through the CSCS callback shape. */
	zassert_ok(radiant_sensor_csc_set_cumulative_cb(500000u, &p));
	zassert_equal(radiant_sensor_csc_wheel_total(&p), 500000u);
	zassert_ok(radiant_sensor_csc_wheel(&p, 2, 2048));

	radiant_sensor_csc_meas(&p, &m);
	radiant_sensor_csc_bsc_wheel(&p, &after);
	zassert_equal(m.wheel_revs, 500002u);
	/* The ANT+ accumulator moved by the 2 revolutions only. */
	zassert_equal((uint16_t)(after.revs - before.revs), 2);
}

ZTEST(radiant_sensor_csc, test_ble_cadence)
{
	struct radiant_ble_cscs_meas m;

	zassert_false(radiant_sensor_csc_ble_step(&p, 0, false, &m));
	zassert_true(radiant_sensor_csc_ble_step(&p, 5, true, &m)); /* at once */
	zassert_false(radiant_sensor_csc_ble_step(&p, 500, true, &m));
	zassert_false(radiant_sensor_csc_ble_step(&p, 1004, true, &m));
	zassert_true(radiant_sensor_csc_ble_step(&p, 1005, true, &m));
	/* Unsubscribed: the next subscriber is notified at once. */
	zassert_false(radiant_sensor_csc_ble_step(&p, 1200, false, &m));
	zassert_true(radiant_sensor_csc_ble_step(&p, 1300, true, &m));
	/* Wrap of the ms clock. */
	radiant_sensor_csc_init(&p, true, true);
	zassert_true(radiant_sensor_csc_ble_step(&p, 0xFFFFFF00u, true, &m));
	zassert_false(radiant_sensor_csc_ble_step(&p, 0x00000100u, true, &m));
	zassert_true(radiant_sensor_csc_ble_step(&p, 0x000002E8u, true, &m));
}

/*
 * One ride: 90 rpm and a 2096 mm wheel at ~30 km/h, the driver reporting
 * each revolution. The ANT+ combined page, decoded and run through the
 * receive-side calculator, and the CSC Measurement bytes carry the same
 * events.
 */
ZTEST(radiant_sensor_csc, test_same_events_both_radios)
{
	static struct radiant_profile_bsc_tx tx;
	const struct radiant_profile_bsc_tx_cfg cfg = { .device_type = 0x79 };
	struct radiant_profile_bsc_calc cad_calc, spd_calc;
	struct radiant_profile_bsc_result r;
	struct radiant_profile_bsc_event ev, cad, spd;
	struct radiant_ble_cscs_meas m;
	uint8_t body[8];
	uint8_t ble[RADIANT_BLE_CSCS_MEAS_MAX];
	int rc_cad = -1, rc_spd = -1;
	uint16_t cad_val = 0, spd_val = 0;

	zassert_ok(radiant_profile_bsc_tx_init(&tx, &cfg));
	radiant_profile_bsc_calc_init(&cad_calc, 0);
	radiant_profile_bsc_calc_init(&spd_calc, 0);

	/* Crank every 2/3 s = 682.67/1024; wheel every 0.2515 s ~ 257.5/1024. */
	for (uint32_t t_ms = 0; t_ms <= 10000u; t_ms += 250u) {
		uint32_t crank_n = t_ms * 3u / 2000u;     /* revs so far */
		uint32_t wheel_n = t_ms * 10u / 2515u;    /* revs so far */

		/* Feed whole revolutions as they happen. */
		while (radiant_sensor_csc_wheel_total(&p) < wheel_n) {
			uint32_t k = radiant_sensor_csc_wheel_total(&p) + 1u;

			zassert_ok(radiant_sensor_csc_wheel(&p, 1, (uint16_t)(k * 2515u * 1024u / 10000u)));
		}
		radiant_sensor_csc_bsc_crank(&p, &ev);
		while (ev.revs < crank_n) {
			uint32_t k = ev.revs + 1u;

			zassert_ok(radiant_sensor_csc_crank(&p, 1, (uint16_t)(k * 2048u / 3u)));
			radiant_sensor_csc_bsc_crank(&p, &ev);
		}

		/* ANT+: the master's page, decoded at the receiver. */
		radiant_sensor_csc_bsc_crank(&p, &cad);
		radiant_sensor_csc_bsc_wheel(&p, &spd);
		radiant_profile_bsc_tx_set_crank(&tx, &cad);
		radiant_profile_bsc_tx_set_wheel(&tx, &spd);
		zassert_equal(radiant_profile_bsc_tx_next(&tx, body), RADIANT_PROFILE_SLOT_DATA);
		zassert_ok(radiant_profile_bsc_decode_combined(body, &cad, &spd));
		rc_cad = radiant_profile_bsc_calc_update(&cad_calc, &cad, t_ms,
							 RADIANT_PROFILE_BSC_KIND_CADENCE, 0, &r);
		if (rc_cad == RADIANT_PROFILE_BSC_NEW) {
			cad_val = r.value;
		}
		rc_spd = radiant_profile_bsc_calc_update(&spd_calc, &spd, t_ms,
							 RADIANT_PROFILE_BSC_KIND_SPEED, 2096, &r);
		if (rc_spd == RADIANT_PROFILE_BSC_NEW) {
			spd_val = r.value;
		}

		/* BLE: the same events in the CSC Measurement. */
		radiant_sensor_csc_meas(&p, &m);
		zassert_equal(radiant_ble_cscs_encode(&m, ble, sizeof(ble)), 11);
		zassert_equal(ble[1] | (ble[2] << 8), spd.revs, "t %u", t_ms);
		zassert_equal(ble[5] | (ble[6] << 8), spd.time_1024);
		zassert_equal(ble[7] | (ble[8] << 8), cad.revs);
		zassert_equal(ble[9] | (ble[10] << 8), cad.time_1024);
	}
	/* 90 rpm within 1 rpm; 2096 mm / 0.2515 s = 8334 mm/s within 1 %. */
	zassert_within(cad_val, 9000, 100, "cadence %u", cad_val);
	zassert_within(spd_val, 8334, 84, "speed %u", spd_val);
}
