/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Weight Measurement, Weight Scale Feature and Body Composition Measurement
 * encoders, against byte vectors written out from the record layouts in
 * <radiant/radiant_ble_wss.h> and <radiant/radiant_ble_bcs.h>.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_bcs.h>
#include <radiant/radiant_ble_wss.h>

/* ── Weight Measurement ─────────────────────────────────────────────────── */

/* What apps/scale indicates for a stable 75.00 kg reading: SI, no optional
 * field, 75.00 kg = 15000 x 0.005 kg. The same 3 bytes the scale's
 * hand-written service sent. */
ZTEST(scale_wss, test_scale_reading_bytes)
{
	struct radiant_ble_wss_meas m = { .weight = radiant_ble_wss_weight_si(7500u) };
	static const uint8_t want[] = { 0x00, 0x98, 0x3A };
	uint8_t b[RADIANT_BLE_WSS_MEAS_MAX];

	zassert_equal(radiant_ble_wss_encode(&m, b, sizeof(b)), 3);
	zassert_mem_equal(b, want, sizeof(want));
	zassert_equal(radiant_ble_wss_encode(&m, b, 2u), -ENOMEM);
	zassert_equal(radiant_ble_wss_encode(&m, b, 3u), 3);
}

/* The old service's conversion: x2 up to 327.67 kg, 0xFFFF above - which
 * also covers the ANT+ "computing" (0xFFFE) and "invalid" (0xFFFF) codes. */
ZTEST(scale_wss, test_si_weight_matches_the_old_conversion)
{
	static const uint32_t in[] = { 0u, 1u, 7520u, 32766u, 32767u, 32768u, 60000u,
				       0xFFFEu, 0xFFFFu, 0x10000u };

	for (size_t i = 0; i < ARRAY_SIZE(in); i++) {
		uint16_t old = (in[i] <= 32767u) ? (uint16_t)(in[i] * 2u) : UINT16_MAX;

		zassert_equal(radiant_ble_wss_weight_si(in[i]), old, "kg_100 %u", in[i]);
	}
	zassert_equal(radiant_ble_wss_weight_si(32767u), 65534u, "327.67 kg, the largest");
}

ZTEST(scale_wss, test_imperial_weight)
{
	/* 75.00 kg = 165.3467 lb -> 16535 x 0.01 lb. */
	zassert_equal(radiant_ble_wss_weight_imperial(7500u), 16535u);
	zassert_equal(radiant_ble_wss_weight_imperial(0u), 0u);
	/* 1 kg = 2.2046 lb -> 220. */
	zassert_equal(radiant_ble_wss_weight_imperial(100u), 220u);
	/* 297.25 kg = 655.32 lb fits; 300 kg = 661.39 lb does not. */
	zassert_equal(radiant_ble_wss_weight_imperial(29725u), 65532u);
	zassert_equal(radiant_ble_wss_weight_imperial(30000u),
		      RADIANT_BLE_WSS_WEIGHT_UNSUCCESSFUL);
}

ZTEST(scale_wss, test_every_field_in_order)
{
	struct radiant_ble_wss_meas m = {
		.imperial = true,
		.weight = 16535u,
		.has_time = true,
		.time = { .year = 2026u, .month = 12u, .day = 9u, .hours = 7u,
			  .minutes = 30u, .seconds = 59u },
		.has_user = true,
		.user_id = 2u,
		.has_bmi_height = true,
		.bmi_deci = 245u,
		.height = 709u, /* 70.9 in */
	};
	static const uint8_t want[RADIANT_BLE_WSS_MEAS_MAX] = {
		0x0F,                               /* imperial, time, user, BMI+height */
		0x97, 0x40,                         /* 16535 */
		0xEA, 0x07, 12u, 9u, 7u, 30u, 59u,  /* 2026-12-09 07:30:59 */
		0x02,                               /* user 2 */
		0xF5, 0x00,                         /* BMI 24.5 */
		0xC5, 0x02,                         /* 70.9 in */
	};
	uint8_t b[RADIANT_BLE_WSS_MEAS_MAX];

	zassert_equal(radiant_ble_wss_encode(&m, b, sizeof(b)), (int)RADIANT_BLE_WSS_MEAS_MAX);
	zassert_mem_equal(b, want, sizeof(want));
	zassert_equal(radiant_ble_wss_encode(&m, b, sizeof(b) - 1u), -ENOMEM);

	/* Each optional group alone. */
	m.has_time = false;
	m.has_bmi_height = false;
	zassert_equal(radiant_ble_wss_encode(&m, b, sizeof(b)), 4);
	zassert_equal(b[0], 0x05);
	zassert_equal(b[3], 0x02);
	m.has_user = false;
	m.has_bmi_height = true;
	m.imperial = false;
	zassert_equal(radiant_ble_wss_encode(&m, b, sizeof(b)), 7);
	zassert_equal(b[0], 0x08);
}

/* A failed measurement is the units flag and 0xFFFF: nothing to attribute. */
ZTEST(scale_wss, test_unsuccessful_carries_no_optional_field)
{
	struct radiant_ble_wss_meas m = {
		.imperial = true,
		.weight = RADIANT_BLE_WSS_WEIGHT_UNSUCCESSFUL,
		.has_time = true,
		.has_user = true,
		.has_bmi_height = true,
	};
	uint8_t b[RADIANT_BLE_WSS_MEAS_MAX];

	zassert_equal(radiant_ble_wss_encode(&m, b, sizeof(b)), 3);
	zassert_equal(b[0], 0x01);
	zassert_equal(b[1], 0xFF);
	zassert_equal(b[2], 0xFF);
}

ZTEST(scale_wss, test_null_arguments)
{
	struct radiant_ble_wss_meas m = { 0 };
	uint8_t b[RADIANT_BLE_WSS_MEAS_MAX];

	zassert_equal(radiant_ble_wss_encode(NULL, b, sizeof(b)), -EINVAL);
	zassert_equal(radiant_ble_wss_encode(&m, NULL, sizeof(b)), -EINVAL);
}

/* ── Weight Scale Feature ───────────────────────────────────────────────── */

ZTEST(scale_wss, test_resolution_codes)
{
	zassert_equal(radiant_ble_wss_weight_res_code(50u), 1u, "0.5 kg");
	zassert_equal(radiant_ble_wss_weight_res_code(20u), 2u, "0.2 kg");
	zassert_equal(radiant_ble_wss_weight_res_code(10u), 3u, "0.1 kg");
	zassert_equal(radiant_ble_wss_weight_res_code(5u), 4u, "0.05 kg");
	zassert_equal(radiant_ble_wss_weight_res_code(2u), 5u, "0.02 kg");
	zassert_equal(radiant_ble_wss_weight_res_code(1u), 6u, "0.01 kg");
	zassert_equal(radiant_ble_wss_weight_res_code(0u), 0u);
	zassert_equal(radiant_ble_wss_weight_res_code(3u), 0u, "no code names 0.03 kg");
	zassert_equal(radiant_ble_wss_weight_res_code(255u), 0u);
}

/* The values the scale's hand-written service had as constants: 0x30 for
 * CONFIG_SCALE_RESOLUTION=1, 0x18 for 10, 0 otherwise. */
ZTEST(scale_wss, test_feature_matches_the_old_constants)
{
	zassert_equal(radiant_ble_wss_feature(false, false, false,
					      radiant_ble_wss_weight_res_code(1u), 0u), 0x30u);
	zassert_equal(radiant_ble_wss_feature(false, false, false,
					      radiant_ble_wss_weight_res_code(10u), 0u), 0x18u);
	zassert_equal(radiant_ble_wss_feature(false, false, false,
					      radiant_ble_wss_weight_res_code(7u), 0u), 0u);
}

ZTEST(scale_wss, test_feature_bits)
{
	/* Time stamp, multi-user, BMI, 0.005 kg (7), 0.001 m (3). */
	zassert_equal(radiant_ble_wss_feature(true, true, true, 7u, 3u),
		      0x07u | (7u << 3) | (3u << 7));
	zassert_equal(radiant_ble_wss_feature(true, true, true, 7u, 3u), 0x1BFu);
	/* Out-of-range codes are masked to their fields. */
	zassert_equal(radiant_ble_wss_feature(false, false, false, 0x1Fu, 0x0Fu),
		      (0x0Fu << 3) | (0x07u << 7));
}

/* A measurement may carry only the optional fields its Feature declares. */
ZTEST(scale_wss, test_meas_fits_feature)
{
	struct radiant_ble_wss_meas m = { .weight = 15000u };
	uint32_t none = radiant_ble_wss_feature(false, false, false, 3u, 0u);
	uint32_t all = radiant_ble_wss_feature(true, true, true, 3u, 3u);

	zassert_true(radiant_ble_wss_meas_fits_feature(&m, none), "weight only");
	m.has_time = true;
	zassert_false(radiant_ble_wss_meas_fits_feature(&m, none));
	zassert_true(radiant_ble_wss_meas_fits_feature(&m, RADIANT_BLE_WSS_FEAT_TIME_STAMP));
	m.has_time = false;
	m.has_user = true;
	zassert_false(radiant_ble_wss_meas_fits_feature(&m, RADIANT_BLE_WSS_FEAT_TIME_STAMP));
	zassert_true(radiant_ble_wss_meas_fits_feature(&m, RADIANT_BLE_WSS_FEAT_MULTI_USER));
	m.has_user = false;
	m.has_bmi_height = true;
	zassert_false(radiant_ble_wss_meas_fits_feature(&m, RADIANT_BLE_WSS_FEAT_MULTI_USER));
	zassert_true(radiant_ble_wss_meas_fits_feature(&m, RADIANT_BLE_WSS_FEAT_BMI));
	m.has_time = true;
	m.has_user = true;
	zassert_true(radiant_ble_wss_meas_fits_feature(&m, all));
	/* An unsuccessful measurement sends no optional field. */
	m.weight = RADIANT_BLE_WSS_WEIGHT_UNSUCCESSFUL;
	zassert_true(radiant_ble_wss_meas_fits_feature(&m, none));
	zassert_false(radiant_ble_wss_meas_fits_feature(NULL, all));
}

/* ── Body Composition Measurement (encoder only) ────────────────────────── */

ZTEST(scale_wss, test_bcs_minimal_and_weight_height)
{
	struct radiant_ble_bcs_meas m = { .body_fat_deci = 250u };
	uint8_t b[RADIANT_BLE_BCS_MEAS_MAX];

	zassert_equal(radiant_ble_bcs_encode(&m, b, sizeof(b)), 4);
	zassert_equal(b[0], 0x00);
	zassert_equal(b[1], 0x00);
	zassert_equal(b[2], 0xFA);
	zassert_equal(b[3], 0x00);

	m.flags = RADIANT_BLE_BCS_FLAG_WEIGHT | RADIANT_BLE_BCS_FLAG_HEIGHT;
	m.weight = 15000u;
	m.height = 1800u;
	zassert_equal(radiant_ble_bcs_encode(&m, b, sizeof(b)), 8);
	zassert_equal(b[1], 0x0C);
	zassert_equal(b[4] | (b[5] << 8), 15000);
	zassert_equal(b[6] | (b[7] << 8), 1800);
	zassert_equal(radiant_ble_bcs_encode(&m, b, 7u), -ENOMEM);
}

ZTEST(scale_wss, test_bcs_every_field_in_order)
{
	struct radiant_ble_bcs_meas m = {
		.flags = 0x0FFFu,            /* every field; no multi-packet */
		.body_fat_deci = 0x0201u,
		.time = { .year = 0x0403u, .month = 5u, .day = 6u, .hours = 7u,
			  .minutes = 8u, .seconds = 9u },
		.user_id = 0x0Au,
		.basal_metab_kj = 0x0C0Bu,
		.muscle_pct_deci = 0x0E0Du,
		.muscle_mass = 0x100Fu,
		.fat_free_mass = 0x1211u,
		.soft_lean_mass = 0x1413u,
		.body_water_mass = 0x1615u,
		.impedance_deci = 0x1817u,
		.weight = 0x1A19u,
		.height = 0x1C1Bu,
	};
	static const uint8_t want[RADIANT_BLE_BCS_MEAS_MAX] = {
		0xFF, 0x0F, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
		0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12,
		0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C,
	};
	uint8_t b[RADIANT_BLE_BCS_MEAS_MAX];

	zassert_equal(radiant_ble_bcs_len(m.flags), (int)RADIANT_BLE_BCS_MEAS_MAX);
	zassert_equal(radiant_ble_bcs_encode(&m, b, sizeof(b)), (int)RADIANT_BLE_BCS_MEAS_MAX);
	zassert_mem_equal(b, want, sizeof(want));

	/* The multi-packet flag adds no field. */
	zassert_equal(radiant_ble_bcs_len(RADIANT_BLE_BCS_FLAG_MULTI_PACKET), 4);
}

ZTEST(scale_wss, test_bcs_errors_and_feature)
{
	struct radiant_ble_bcs_meas m = { 0 };
	uint8_t b[RADIANT_BLE_BCS_MEAS_MAX];

	zassert_equal(radiant_ble_bcs_encode(NULL, b, sizeof(b)), -EINVAL);
	zassert_equal(radiant_ble_bcs_encode(&m, NULL, sizeof(b)), -EINVAL);
	for (unsigned int bit = 13u; bit < 16u; bit++) {
		m.flags = (uint16_t)(1u << bit);
		zassert_equal(radiant_ble_bcs_len(m.flags), -EINVAL);
		zassert_equal(radiant_ble_bcs_encode(&m, b, sizeof(b)), -EINVAL);
	}
	m.flags = 0u;
	zassert_equal(radiant_ble_bcs_encode(&m, b, 3u), -ENOMEM);

	/* Weight + height present, 0.005 kg mass (7), 0.001 m height (3). */
	zassert_equal(radiant_ble_bcs_feature(RADIANT_BLE_BCS_FEAT_WEIGHT |
						      RADIANT_BLE_BCS_FEAT_HEIGHT, 7u, 3u),
		      (1u << 9) | (1u << 10) | (7u << 11) | (3u << 15));
	/* Bits above 10 in `bits` and over-range codes are masked. */
	zassert_equal(radiant_ble_bcs_feature(0xFFFFFFFFu, 0xFFu, 0xFFu),
		      0x7FFu | (0x0Fu << 11) | (0x07u << 15));
}

ZTEST_SUITE(scale_wss, NULL, NULL, NULL, NULL, NULL);
