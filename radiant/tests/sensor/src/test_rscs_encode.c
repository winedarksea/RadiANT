/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * radiant_ble_rscs_encode(), the pure RSC Measurement (0x2A53) encoder, and
 * the unit helpers moved from apps/treadmill: field order and units (speed
 * 1/256 m/s, cadence STEPS/min, stride 1/100 m, total 1/10 m), the Feature
 * mask on the optional fields and the running bit, and the buffer cap.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_rscs.h>

#define ALL_FEAT (RADIANT_BLE_RSCS_FEAT_STRIDE | RADIANT_BLE_RSCS_FEAT_TOTAL | \
		  RADIANT_BLE_RSCS_FEAT_WALK_RUN)

ZTEST_SUITE(radiant_rscs_encode, NULL, NULL, NULL, NULL, NULL);

static const struct radiant_ble_rscs_meas full = {
	.speed_256 = 768u,     /* 3 m/s */
	.cadence_spm = 170u,
	.stride_present = true,
	.stride_cm = 120u,
	.total_present = true,
	.total_dm = 10000u,    /* 1 km */
	.running = true,
};

ZTEST(radiant_rscs_encode, test_every_field_in_order)
{
	static const uint8_t want[] = { 0x07, 0x00, 0x03, 0xAA, 0x78, 0x00,
					0x10, 0x27, 0x00, 0x00 };
	uint8_t buf[RADIANT_BLE_RSCS_MEAS_MAX];

	zassert_equal(radiant_ble_rscs_encode(&full, ALL_FEAT, buf, sizeof(buf)),
		      (int)sizeof(want));
	zassert_mem_equal(buf, want, sizeof(want));
}

ZTEST(radiant_rscs_encode, test_features_mask_optional_fields)
{
	uint8_t buf[RADIANT_BLE_RSCS_MEAS_MAX];

	/* No Feature: the mandatory four bytes, running bit cleared too. */
	zassert_equal(radiant_ble_rscs_encode(&full, 0u, buf, sizeof(buf)), 4);
	zassert_equal(buf[0], 0x00);
	zassert_equal(buf[3], 170u);

	/* Total Distance only: flag bit 1, the UINT32 straight after cadence. */
	zassert_equal(radiant_ble_rscs_encode(&full, RADIANT_BLE_RSCS_FEAT_TOTAL, buf,
					      sizeof(buf)), 8);
	zassert_equal(buf[0], RADIANT_BLE_RSCS_FLAG_TOTAL);
	zassert_equal(buf[4], 0x10);
	zassert_equal(buf[5], 0x27);

	/* Stride only. */
	zassert_equal(radiant_ble_rscs_encode(&full, RADIANT_BLE_RSCS_FEAT_STRIDE, buf,
					      sizeof(buf)), 6);
	zassert_equal(buf[0], RADIANT_BLE_RSCS_FLAG_STRIDE);
	zassert_equal(buf[4], 120u);
	zassert_equal(buf[5], 0u);

	/* Claimed but not present: not sent. Walking: bit 2 clear. */
	struct radiant_ble_rscs_meas m = full;

	m.stride_present = false;
	m.total_present = false;
	m.running = false;
	zassert_equal(radiant_ble_rscs_encode(&m, ALL_FEAT, buf, sizeof(buf)), 4);
	zassert_equal(buf[0], 0x00);
}

ZTEST(radiant_rscs_encode, test_cap_and_null)
{
	uint8_t buf[RADIANT_BLE_RSCS_MEAS_MAX];

	zassert_equal(radiant_ble_rscs_encode(&full, ALL_FEAT, buf, 9u), -ENOMEM);
	zassert_equal(radiant_ble_rscs_encode(&full, 0u, buf, 3u), -ENOMEM);
	zassert_equal(radiant_ble_rscs_encode(&full, 0u, buf, 4u), 4);
	zassert_equal(radiant_ble_rscs_encode(NULL, 0u, buf, sizeof(buf)), -EINVAL);
	zassert_equal(radiant_ble_rscs_encode(&full, 0u, NULL, 4u), -EINVAL);
}

ZTEST(radiant_rscs_encode, test_speed_units)
{
	zassert_equal(radiant_ble_rscs_speed_from_mm_s(1000u), 256u);
	zassert_equal(radiant_ble_rscs_speed_from_mm_s(3000u), 768u);
	zassert_equal(radiant_ble_rscs_speed_from_mm_s(0u), 0u);
	/* 2 mm/s is 0.512 units: rounds to 1. */
	zassert_equal(radiant_ble_rscs_speed_from_mm_s(2u), 1u);
	/* Saturates rather than wraps, and never overflows the multiply. */
	zassert_equal(radiant_ble_rscs_speed_from_mm_s(300000u), 0xFFFFu);
	zassert_equal(radiant_ble_rscs_speed_from_mm_s(UINT32_MAX), 0xFFFFu);
}

ZTEST(radiant_rscs_encode, test_cadence_is_steps)
{
	/* 85 strides/min (1/16 units) is 170 steps: the factor is two. */
	zassert_equal(radiant_ble_rscs_cadence_from_strides16(85u * 16u), 170u);
	/* Doubled before rounding: 85.5 strides is 171 steps, not 172. */
	zassert_equal(radiant_ble_rscs_cadence_from_strides16(85u * 16u + 8u), 171u);
	zassert_equal(radiant_ble_rscs_cadence_from_strides16(0u), 0u);
	/* Clamped: a wrapped 256 would read as standing still. */
	zassert_equal(radiant_ble_rscs_cadence_from_strides16(200u * 16u), 255u);
	zassert_equal(radiant_ble_rscs_cadence_from_strides16(UINT32_MAX), 255u);
}

ZTEST(radiant_rscs_encode, test_total_distance_is_decimetres)
{
	zassert_equal(radiant_ble_rscs_total_distance_dm(1000000u), 10000u,
		      "1 km is 10000 x 0.1 m");
	zassert_equal(radiant_ble_rscs_total_distance_dm(150u), 1u);
	zassert_equal(radiant_ble_rscs_total_distance_dm(99u), 0u);
	/* Wraps at 32 bits as the field does. */
	zassert_equal(radiant_ble_rscs_total_distance_dm((1ull << 32) * 100u + 500u), 5u);
}

ZTEST(radiant_rscs_encode, test_instantaneous_stride)
{
	/* 3 m/s at 85 strides/min: 3000 * 60 / 85 = 2117.6 mm = 212 cm. */
	zassert_equal(radiant_ble_rscs_stride_cm(3000u, 85u * 16u), 212u);
	/* 2 m/s at 60 strides/min: exactly 2 m. */
	zassert_equal(radiant_ble_rscs_stride_cm(2000u, 60u * 16u), 200u);
	zassert_equal(radiant_ble_rscs_stride_cm(3000u, 0u), 0u);
	zassert_equal(radiant_ble_rscs_stride_cm(0u, 85u * 16u), 0u);
	zassert_equal(radiant_ble_rscs_stride_cm(UINT32_MAX, 1u), 0xFFFFu);
}
