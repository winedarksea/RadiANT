/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * radiant_ble_cscs_encode(), the pure CSCS 1.0 CSC Measurement encoder, and
 * the CSC Feature value: flag combinations, field order and widths (u32 wheel
 * revolutions, u16 times in 1/1024 s, u16 crank revolutions), the buffer cap.
 * Plus the SC Control Point as CSCS uses it (the radiant_ble_sc core with the
 * SC dialect): Set Cumulative Value, calibration refused, ATT 0x80 / 0x81.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_cscs.h>
#include <radiant/radiant_ble_sc.h>

ZTEST_SUITE(radiant_cscs_encode, NULL, NULL, NULL, NULL, NULL);

ZTEST(radiant_cscs_encode, test_wheel_and_crank_vector)
{
	const struct radiant_ble_cscs_meas m = {
		.wheel_present = true, .wheel_revs = 0x12345678, .wheel_time_1024 = 0xABCD,
		.crank_present = true, .crank_revs = 0x0102, .crank_time_1024 = 0x0304,
	};
	uint8_t buf[RADIANT_BLE_CSCS_MEAS_MAX];

	zassert_equal(radiant_ble_cscs_encode(&m, buf, sizeof(buf)), 11);
	zassert_mem_equal(buf, ((uint8_t[]){ 0x03, 0x78, 0x56, 0x34, 0x12, 0xCD, 0xAB,
					     0x02, 0x01, 0x04, 0x03 }), 11);
}

ZTEST(radiant_cscs_encode, test_each_part_alone)
{
	struct radiant_ble_cscs_meas m = {
		.wheel_present = true, .wheel_revs = 0xFFFFFFFF, .wheel_time_1024 = 1,
		.crank_revs = 9, .crank_time_1024 = 9,
	};
	uint8_t buf[RADIANT_BLE_CSCS_MEAS_MAX];

	zassert_equal(radiant_ble_cscs_encode(&m, buf, sizeof(buf)), 7);
	zassert_mem_equal(buf, ((uint8_t[]){ 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0x01, 0x00 }), 7);

	m.wheel_present = false;
	m.crank_present = true;
	zassert_equal(radiant_ble_cscs_encode(&m, buf, sizeof(buf)), 5);
	zassert_mem_equal(buf, ((uint8_t[]){ 0x02, 0x09, 0x00, 0x09, 0x00 }), 5);

	m.crank_present = false;
	zassert_equal(radiant_ble_cscs_encode(&m, buf, sizeof(buf)), 1);
	zassert_equal(buf[0], 0x00);
}

ZTEST(radiant_cscs_encode, test_cap_and_null)
{
	const struct radiant_ble_cscs_meas m = { .wheel_present = true, .crank_present = true };
	uint8_t buf[RADIANT_BLE_CSCS_MEAS_MAX];

	zassert_equal(radiant_ble_cscs_encode(&m, buf, 10), -ENOMEM);
	zassert_equal(radiant_ble_cscs_encode(NULL, buf, sizeof(buf)), -EINVAL);
	zassert_equal(radiant_ble_cscs_encode(&m, NULL, sizeof(buf)), -EINVAL);
}

ZTEST(radiant_cscs_encode, test_feature_bits)
{
	zassert_equal(radiant_ble_cscs_feature(true, false, false), 0x0001);
	zassert_equal(radiant_ble_cscs_feature(false, true, false), 0x0002);
	zassert_equal(radiant_ble_cscs_feature(true, true, true), 0x0007);
	zassert_equal(radiant_ble_cscs_feature(false, false, false), 0x0000);
}

/* The SC Control Point as radiant_ble_cscs.c configures the core. */
ZTEST(radiant_cscs_encode, test_sc_control_point_cscs_dialect)
{
	static const uint8_t locs[] = { RADIANT_BLE_SC_LOC_FRONT_WHEEL,
					RADIANT_BLE_SC_LOC_REAR_WHEEL };
	const struct radiant_ble_sc_sensor s = {
		.cumulative_supported = true, .calibration_supported = false,
		.multiple_locations = true, .locations = locs, .n_locations = 2,
	};
	const struct radiant_ble_sc_dialect *d = &radiant_ble_sc_dialect_sc;
	struct radiant_ble_sc_cp_decision dec;
	uint8_t rsp[8];

	/* Set Cumulative Value 1000: the action, then 10 01 01. */
	dec = radiant_ble_sc_cp_decide(d, &s, (uint8_t[]){ 0x01, 0xE8, 0x03, 0, 0 }, 5, true,
				       false);
	zassert_equal(dec.att_err, 0);
	zassert_equal(dec.action, RADIANT_BLE_SC_ACT_SET_CUMULATIVE);
	zassert_equal(dec.cumulative, 1000);
	dec.result = radiant_ble_sc_result_for(0);
	zassert_equal(radiant_ble_sc_cp_respond(d, &s, &dec, rsp, sizeof(rsp)), 3);
	zassert_mem_equal(rsp, ((uint8_t[]){ 0x10, 0x01, 0x01 }), 3);

	/* Calibration is not CSCS: Op Code Not Supported. */
	dec = radiant_ble_sc_cp_decide(d, &s, (uint8_t[]){ 0x02 }, 1, true, false);
	zassert_equal(dec.result, RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED);

	/* Request Supported Sensor Locations: the list follows. */
	dec = radiant_ble_sc_cp_decide(d, &s, (uint8_t[]){ 0x04 }, 1, true, false);
	zassert_equal(radiant_ble_sc_cp_respond(d, &s, &dec, rsp, sizeof(rsp)), 5);
	zassert_mem_equal(rsp, ((uint8_t[]){ 0x10, 0x04, 0x01, 4, 12 }), 5);

	/* ATT errors: in progress 0x80, CCC not configured 0x81. */
	dec = radiant_ble_sc_cp_decide(d, &s, (uint8_t[]){ 0x04 }, 1, true, true);
	zassert_equal(dec.att_err, 0x80);
	dec = radiant_ble_sc_cp_decide(d, &s, (uint8_t[]){ 0x04 }, 1, false, false);
	zassert_equal(dec.att_err, 0x81);
}
