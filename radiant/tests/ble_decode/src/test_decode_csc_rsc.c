/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * radiant_ble_decode_csc() (CSC Measurement 0x2A5B, CSCS 1.0 3.1) and
 * radiant_ble_decode_rsc() (RSC Measurement 0x2A53, RSCS 1.0 3.1): every flag
 * combination, RFU bits, truncation at every byte.
 *
 * ROUND TRIP: there is no CSCS or RSCS encoder in the module yet (wip/ble-3,
 * wip/ble-4). Their encode -> decode cases go in the sections at the end.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_decode.h>

#include "decode_util.h"

ZTEST_SUITE(radiant_ble_decode_csc, NULL, NULL, NULL, NULL, NULL);
ZTEST_SUITE(radiant_ble_decode_rsc, NULL, NULL, NULL, NULL, NULL);

/* ── CSC ────────────────────────────────────────────────────────────────── */

ZTEST(radiant_ble_decode_csc, test_no_data)
{
	const uint8_t v[] = { 0x00 };
	struct radiant_ble_dec_csc m;

	zassert_equal(radiant_ble_decode_csc(v, sizeof(v), &m), 1);
	zassert_false(m.has_wheel || m.has_crank);
}

ZTEST(radiant_ble_decode_csc, test_wheel_only)
{
	/* 0x00012345 revs, event 0xABCD in 1/1024 s. */
	const uint8_t v[] = { 0x01, 0x45, 0x23, 0x01, 0x00, 0xCD, 0xAB };
	struct radiant_ble_dec_csc m;

	zassert_equal(radiant_ble_decode_csc(v, sizeof(v), &m), 7);
	zassert_true(m.has_wheel);
	zassert_equal(m.wheel_revs, 0x12345u);
	zassert_equal(m.wheel_event_1024ths, 0xABCD);
	zassert_false(m.has_crank);
	check_truncation(dec_csc, v, sizeof(v), sizeof(m));
}

ZTEST(radiant_ble_decode_csc, test_crank_only)
{
	const uint8_t v[] = { 0x02, 0xFF, 0xFF, 0x00, 0x04 };
	struct radiant_ble_dec_csc m;

	zassert_equal(radiant_ble_decode_csc(v, sizeof(v), &m), 5);
	zassert_false(m.has_wheel);
	zassert_true(m.has_crank);
	zassert_equal(m.crank_revs, 0xFFFF);
	zassert_equal(m.crank_event_1024ths, 1024);
	check_truncation(dec_csc, v, sizeof(v), sizeof(m));
}

ZTEST(radiant_ble_decode_csc, test_wheel_and_crank)
{
	const uint8_t v[] = { 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0x01, 0x00, 0x0A, 0x00, 0x02, 0x00 };
	struct radiant_ble_dec_csc m;

	zassert_equal(radiant_ble_decode_csc(v, sizeof(v), &m), 11);
	zassert_equal(m.wheel_revs, 0xFFFFFFFFu);
	zassert_equal(m.wheel_event_1024ths, 1);
	zassert_equal(m.crank_revs, 10);
	zassert_equal(m.crank_event_1024ths, 2);
	check_truncation(dec_csc, v, sizeof(v), sizeof(m));
}

ZTEST(radiant_ble_decode_csc, test_rfu_and_trailing_ignored)
{
	const uint8_t v[] = { 0xFE, 0x01, 0x00, 0x02, 0x00, 0x77 };
	struct radiant_ble_dec_csc m;

	zassert_equal(radiant_ble_decode_csc(v, sizeof(v), &m), 5);
	zassert_equal(m.flags, 0xFE);
	zassert_false(m.has_wheel);
	zassert_true(m.has_crank);
	zassert_equal(m.crank_revs, 1);
}

ZTEST(radiant_ble_decode_csc, test_empty_and_null)
{
	const uint8_t v[] = { 0x00 };
	struct radiant_ble_dec_csc m;

	zassert_equal(radiant_ble_decode_csc(v, 0, &m), -EMSGSIZE);
	zassert_equal(radiant_ble_decode_csc(NULL, 1, &m), -EINVAL);
	zassert_equal(radiant_ble_decode_csc(v, 1, NULL), -EINVAL);
}

/* ROUND TRIP: radiant CSCS encoder -> radiant_ble_decode_csc cases go here
 * when wip/ble-3 merges. */

/* ── RSC ────────────────────────────────────────────────────────────────── */

ZTEST(radiant_ble_decode_rsc, test_mandatory_only)
{
	/* 3.0 m/s = 768/256, 170 spm, walking. */
	const uint8_t v[] = { 0x00, 0x00, 0x03, 170 };
	struct radiant_ble_dec_rsc m;

	zassert_equal(radiant_ble_decode_rsc(v, sizeof(v), &m), 4);
	zassert_equal(m.speed_256ths_mps, 768);
	zassert_equal(m.cadence_spm, 170);
	zassert_false(m.running);
	zassert_false(m.has_stride || m.has_distance);
	check_truncation(dec_rsc, v, sizeof(v), sizeof(m));
}

ZTEST(radiant_ble_decode_rsc, test_stride_only)
{
	const uint8_t v[] = { 0x05, 0x80, 0x04, 180, 0x7D, 0x00 };
	struct radiant_ble_dec_rsc m;

	zassert_equal(radiant_ble_decode_rsc(v, sizeof(v), &m), 6);
	zassert_true(m.running);
	zassert_true(m.has_stride);
	zassert_equal(m.stride_cm, 125);
	zassert_false(m.has_distance);
	check_truncation(dec_rsc, v, sizeof(v), sizeof(m));
}

ZTEST(radiant_ble_decode_rsc, test_distance_only)
{
	/* Distance 0x00ABCDEF dm; its position does not depend on a stride
	 * that is absent. */
	const uint8_t v[] = { 0x02, 0x00, 0x02, 160, 0xEF, 0xCD, 0xAB, 0x00 };
	struct radiant_ble_dec_rsc m;

	zassert_equal(radiant_ble_decode_rsc(v, sizeof(v), &m), 8);
	zassert_false(m.has_stride);
	zassert_true(m.has_distance);
	zassert_equal(m.distance_dm, 0xABCDEFu);
	check_truncation(dec_rsc, v, sizeof(v), sizeof(m));
}

ZTEST(radiant_ble_decode_rsc, test_all_fields)
{
	const uint8_t v[] = { 0x07, 0xFF, 0xFF, 255, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
	struct radiant_ble_dec_rsc m;

	zassert_equal(radiant_ble_decode_rsc(v, sizeof(v), &m), 10);
	zassert_equal(m.speed_256ths_mps, 0xFFFF);
	zassert_equal(m.cadence_spm, 255);
	zassert_equal(m.stride_cm, 0xFFFF);
	zassert_equal(m.distance_dm, 0xFFFFFFFFu);
	zassert_true(m.running);
	check_truncation(dec_rsc, v, sizeof(v), sizeof(m));
}

ZTEST(radiant_ble_decode_rsc, test_rfu_and_trailing_ignored)
{
	const uint8_t v[] = { 0xF8, 0x00, 0x01, 90, 0x12, 0x34 };
	struct radiant_ble_dec_rsc m;

	zassert_equal(radiant_ble_decode_rsc(v, sizeof(v), &m), 4);
	zassert_equal(m.flags, 0xF8);
	zassert_false(m.running || m.has_stride || m.has_distance);
	zassert_equal(m.speed_256ths_mps, 256);
}

ZTEST(radiant_ble_decode_rsc, test_null_arguments)
{
	struct radiant_ble_dec_rsc m;
	const uint8_t v[] = { 0x00, 0x00, 0x03, 170 };

	zassert_equal(radiant_ble_decode_rsc(NULL, 4, &m), -EINVAL);
	zassert_equal(radiant_ble_decode_rsc(v, sizeof(v), NULL), -EINVAL);
}

/* ROUND TRIP: radiant RSCS encoder -> radiant_ble_decode_rsc cases go here
 * when wip/ble-4 merges. */
