/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The Cycling Power Measurement encoder (CPS 1.1, 0x2A63) and the feature
 * word checks. Spec vectors: flags UINT16 LE, Instantaneous Power SINT16,
 * then the optional fields in the specification's order.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_cps.h>

#define ALL_F (RADIANT_BLE_CPS_F_BALANCE | RADIANT_BLE_CPS_F_TORQUE | RADIANT_BLE_CPS_F_WHEEL | \
	       RADIANT_BLE_CPS_F_CRANK | RADIANT_BLE_CPS_F_ENERGY | RADIANT_BLE_CPS_F_OFFSET_IND)

static struct radiant_ble_cps_meas full(void)
{
	struct radiant_ble_cps_meas m;

	memset(&m, 0, sizeof(m));
	m.power_w = 250;
	m.balance_present = true;
	m.balance_half_pct = 104; /* 52 % */
	m.balance_left_ref = true;
	m.torque_present = true;
	m.acc_torque_32nm = 0x1234;
	m.torque_crank_source = true;
	m.wheel_present = true;
	m.wheel_revs = 0x01020304u;
	m.wheel_time_2048 = 0xBEEF;
	m.crank_present = true;
	m.crank_revs = 0x0506;
	m.crank_time_1024 = 0xCAFE;
	m.energy_present = true;
	m.energy_kj = 0x0708;
	m.offset_indicator = true;
	return m;
}

ZTEST(cps_encode, test_power_only)
{
	struct radiant_ble_cps_meas m = { .power_w = 200 };
	uint8_t buf[RADIANT_BLE_CPS_MEAS_MAX];
	static const uint8_t want[] = { 0x00, 0x00, 0xC8, 0x00 };

	zassert_equal(radiant_ble_cps_encode(&m, ALL_F, buf, sizeof(buf)), 4);
	zassert_mem_equal(buf, want, sizeof(want));
}

ZTEST(cps_encode, test_negative_power_is_sint16)
{
	struct radiant_ble_cps_meas m = { .power_w = -5 };
	uint8_t buf[4];

	zassert_equal(radiant_ble_cps_encode(&m, 0u, buf, sizeof(buf)), 4);
	zassert_equal(buf[2], 0xFB);
	zassert_equal(buf[3], 0xFF);
}

ZTEST(cps_encode, test_every_field_in_spec_order)
{
	struct radiant_ble_cps_meas m = full();
	uint8_t buf[RADIANT_BLE_CPS_MEAS_MAX];
	/* flags 0x183F: balance, left ref, torque, crank source, wheel, crank,
	 * energy, offset indicator. */
	static const uint8_t want[] = {
		0x3F, 0x18,             /* flags */
		0xFA, 0x00,             /* 250 W */
		104,                    /* balance */
		0x34, 0x12,             /* accumulated torque */
		0x04, 0x03, 0x02, 0x01, /* wheel revolutions */
		0xEF, 0xBE,             /* last wheel event time */
		0x06, 0x05,             /* crank revolutions */
		0xFE, 0xCA,             /* last crank event time */
		0x08, 0x07,             /* accumulated energy */
	};

	zassert_equal(radiant_ble_cps_encode(&m, ALL_F, buf, sizeof(buf)), (int)sizeof(want));
	zassert_mem_equal(buf, want, sizeof(want));
	zassert_equal(sizeof(want), RADIANT_BLE_CPS_MEAS_MAX);
}

ZTEST(cps_encode, test_fields_without_feature_are_dropped)
{
	struct radiant_ble_cps_meas m = full();
	uint8_t buf[RADIANT_BLE_CPS_MEAS_MAX];
	static const uint8_t want[] = {
		0x20, 0x00, 0xFA, 0x00, 0x06, 0x05, 0xFE, 0xCA,
	};

	/* Crank data only: no balance, torque, wheel, energy or indicator. */
	zassert_equal(radiant_ble_cps_encode(&m, RADIANT_BLE_CPS_F_CRANK, buf, sizeof(buf)),
		      (int)sizeof(want));
	zassert_mem_equal(buf, want, sizeof(want));
}

ZTEST(cps_encode, test_crank_and_energy_layout)
{
	struct radiant_ble_cps_meas m = { .power_w = 1, .crank_present = true, .crank_revs = 1,
					  .crank_time_1024 = 2, .energy_present = true,
					  .energy_kj = 3 };
	uint8_t buf[RADIANT_BLE_CPS_MEAS_MAX];
	static const uint8_t want[] = {
		0x20, 0x08, 0x01, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00,
	};

	zassert_equal(radiant_ble_cps_encode(&m, ALL_F, buf, sizeof(buf)), (int)sizeof(want));
	zassert_mem_equal(buf, want, sizeof(want));
}

ZTEST(cps_encode, test_balance_reference_unknown)
{
	struct radiant_ble_cps_meas m = { .power_w = 0, .balance_present = true,
					  .balance_half_pct = 100 };
	uint8_t buf[8];

	zassert_equal(radiant_ble_cps_encode(&m, ALL_F, buf, sizeof(buf)), 5);
	zassert_equal(buf[0], 0x01, "bit 1 clear: reference unknown");
	zassert_equal(buf[4], 100);
}

ZTEST(cps_encode, test_cap)
{
	struct radiant_ble_cps_meas m = full();
	uint8_t buf[RADIANT_BLE_CPS_MEAS_MAX];

	zassert_equal(radiant_ble_cps_encode(&m, ALL_F, buf, RADIANT_BLE_CPS_MEAS_MAX - 1u),
		      -ENOMEM);
	zassert_equal(radiant_ble_cps_encode(&m, 0u, buf, 3u), -ENOMEM);
	zassert_equal(radiant_ble_cps_encode(&m, 0u, buf, 4u), 4);
	zassert_equal(radiant_ble_cps_encode(NULL, 0u, buf, 4u), -EINVAL);
	zassert_equal(radiant_ble_cps_encode(&m, 0u, NULL, 4u), -EINVAL);
}

ZTEST(cps_encode, test_features_valid)
{
	zassert_true(radiant_ble_cps_features_valid(0u));
	zassert_true(radiant_ble_cps_features_valid(RADIANT_BLE_CPS_F_IMPLEMENTED &
						    ~RADIANT_BLE_CPS_F_DIST_FOR_USE));
	zassert_true(radiant_ble_cps_features_valid(RADIANT_BLE_CPS_F_DIST_FOR_USE));
	zassert_false(radiant_ble_cps_features_valid(RADIANT_BLE_CPS_F_DIST_FOR_USE |
						     RADIANT_BLE_CPS_F_DIST_NOT_FOR_USE),
		      "bits 20-21 = 11 is reserved");
	zassert_false(radiant_ble_cps_features_valid(RADIANT_BLE_CPS_F_EXTREME_MAG));
	zassert_false(radiant_ble_cps_features_valid(RADIANT_BLE_CPS_F_MASKING));
	zassert_false(radiant_ble_cps_features_valid(RADIANT_BLE_CPS_F_CHAIN_LENGTH));
	zassert_false(radiant_ble_cps_features_valid(RADIANT_BLE_CPS_F_ENHANCED_OFFSET));
	zassert_false(radiant_ble_cps_features_valid(1u << 22));
}

ZTEST(cps_encode, test_crank_length_range)
{
	zassert_false(radiant_ble_cps_crank_length_valid(219u));
	zassert_true(radiant_ble_cps_crank_length_valid(220u));   /* 110.0 mm */
	zassert_true(radiant_ble_cps_crank_length_valid(345u));   /* 172.5 mm */
	zassert_true(radiant_ble_cps_crank_length_valid(473u));   /* 236.5 mm */
	zassert_false(radiant_ble_cps_crank_length_valid(474u));
}

ZTEST_SUITE(cps_encode, NULL, NULL, NULL, NULL, NULL);
