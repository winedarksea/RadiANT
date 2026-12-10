/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * radiant_ble_decode_cps(), the Cycling Power Measurement (0x2A63, CPS 1.1
 * 3.2) decoder: every one of the thirteen flag bits, alone and all together,
 * the 12+12-bit angle packing, signed fields, RFU bits and truncation at every
 * byte.
 *
 * ROUND TRIP: there is no CPS encoder in the module yet (wip/ble-2 adds one).
 * Its encode -> decode cases go in the section at the end of this file.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_decode.h>

#include "decode_util.h"

ZTEST_SUITE(radiant_ble_decode_cps, NULL, NULL, NULL, NULL, NULL);

/* Every optional field and flag bit set (bits 6 and 7 together, which CPS
 * does not let one sensor do, still have a determined layout), with distinct
 * values per field:
 *
 *   flags 0x1FFF, power -100 W, balance 101 (50.5 %), acc torque 0x1234,
 *   wheel 0x89ABCDEF / 0xF00D, crank 0xBEEF / 0xCAFE, force +1500 / -300 N,
 *   torque +640 / -64 (1/32 Nm), angles max 0x123 min 0xB4, TDS 15, BDS 195,
 *   energy 0x0102 kJ.
 */
static const uint8_t all_fields[] = {
	0xFF, 0x1F,             /* flags */
	0x9C, 0xFF,             /* power -100 */
	0x65,                   /* balance */
	0x34, 0x12,             /* acc torque */
	0xEF, 0xCD, 0xAB, 0x89, /* wheel revs */
	0x0D, 0xF0,             /* wheel event */
	0xEF, 0xBE,             /* crank revs */
	0xFE, 0xCA,             /* crank event */
	0xDC, 0x05,             /* force max 1500 */
	0xD4, 0xFE,             /* force min -300 */
	0x80, 0x02,             /* torque max 640 */
	0xC0, 0xFF,             /* torque min -64 */
	0x23, 0x41, 0x0B,       /* angles: max 0x123 | min 0x0B4 << 12 */
	0x0F, 0x00,             /* top dead spot 15 */
	0xC3, 0x00,             /* bottom dead spot 195 */
	0x02, 0x01,             /* acc energy 0x0102 */
};

ZTEST(radiant_ble_decode_cps, test_power_only)
{
	const uint8_t v[] = { 0x00, 0x00, 0xFA, 0x00 };
	struct radiant_ble_dec_cps m;

	zassert_equal(radiant_ble_decode_cps(v, sizeof(v), &m), 4);
	zassert_equal(m.power_w, 250);
	zassert_false(m.has_balance || m.has_acc_torque || m.has_wheel || m.has_crank ||
		      m.has_extreme_force || m.has_extreme_torque || m.has_extreme_angles ||
		      m.has_top_dead_spot || m.has_bottom_dead_spot || m.has_acc_energy);
	zassert_false(m.balance_ref_left || m.torque_crank_based || m.offset_compensation);
}

ZTEST(radiant_ble_decode_cps, test_negative_power)
{
	const uint8_t v[] = { 0x00, 0x00, 0x00, 0x80 };
	struct radiant_ble_dec_cps m;

	zassert_equal(radiant_ble_decode_cps(v, sizeof(v), &m), 4);
	zassert_equal(m.power_w, -32768);
}

ZTEST(radiant_ble_decode_cps, test_every_field)
{
	struct radiant_ble_dec_cps m;

	zassert_equal(sizeof(all_fields), 34);
	zassert_equal(radiant_ble_decode_cps(all_fields, sizeof(all_fields), &m), 34);
	zassert_equal(m.flags, 0x1FFF);
	zassert_equal(m.power_w, -100);
	zassert_true(m.has_balance);
	zassert_equal(m.balance_half_pct, 101);
	zassert_true(m.balance_ref_left);
	zassert_true(m.has_acc_torque);
	zassert_equal(m.acc_torque_32nds_nm, 0x1234);
	zassert_true(m.torque_crank_based);
	zassert_true(m.has_wheel);
	zassert_equal(m.wheel_revs, 0x89ABCDEFu);
	zassert_equal(m.wheel_event_2048ths, 0xF00D);
	zassert_true(m.has_crank);
	zassert_equal(m.crank_revs, 0xBEEF);
	zassert_equal(m.crank_event_1024ths, 0xCAFE);
	zassert_true(m.has_extreme_force);
	zassert_equal(m.force_max_n, 1500);
	zassert_equal(m.force_min_n, -300);
	zassert_true(m.has_extreme_torque);
	zassert_equal(m.torque_max_32nds_nm, 640);
	zassert_equal(m.torque_min_32nds_nm, -64);
	zassert_true(m.has_extreme_angles);
	zassert_equal(m.angle_max_deg, 0x123);
	zassert_equal(m.angle_min_deg, 0x0B4);
	zassert_true(m.has_top_dead_spot);
	zassert_equal(m.top_dead_spot_deg, 15);
	zassert_true(m.has_bottom_dead_spot);
	zassert_equal(m.bottom_dead_spot_deg, 195);
	zassert_true(m.has_acc_energy);
	zassert_equal(m.acc_energy_kj, 0x0102);
	zassert_true(m.offset_compensation);
}

ZTEST(radiant_ble_decode_cps, test_every_field_truncated)
{
	check_truncation(dec_cps, all_fields, sizeof(all_fields),
			 sizeof(struct radiant_ble_dec_cps));
}

/* Each field-gating bit on its own: its size, its presence flag and nothing
 * else's, and every prefix of it truncated. */
ZTEST(radiant_ble_decode_cps, test_each_field_alone)
{
	static const struct {
		uint16_t bit;
		size_t size;
	} fields[] = {
		{ RADIANT_BLE_DEC_CPS_BALANCE, 1 },
		{ RADIANT_BLE_DEC_CPS_ACC_TORQUE, 2 },
		{ RADIANT_BLE_DEC_CPS_WHEEL, 6 },
		{ RADIANT_BLE_DEC_CPS_CRANK, 4 },
		{ RADIANT_BLE_DEC_CPS_EXTREME_FORCE, 4 },
		{ RADIANT_BLE_DEC_CPS_EXTREME_TORQUE, 4 },
		{ RADIANT_BLE_DEC_CPS_EXTREME_ANGLES, 3 },
		{ RADIANT_BLE_DEC_CPS_TOP_DEAD_SPOT, 2 },
		{ RADIANT_BLE_DEC_CPS_BOTTOM_DEAD_SPOT, 2 },
		{ RADIANT_BLE_DEC_CPS_ACC_ENERGY, 2 },
	};
	struct radiant_ble_dec_cps m;

	for (size_t i = 0; i < ARRAY_SIZE(fields); i++) {
		uint8_t v[16] = { (uint8_t)fields[i].bit, (uint8_t)(fields[i].bit >> 8), 0x2C,
				  0x01 };
		size_t len = 4u + fields[i].size;
		uint16_t present = 0;

		for (size_t k = 4; k < len; k++) {
			v[k] = (uint8_t)(0x11u * (k - 3u));
		}
		zassert_equal(radiant_ble_decode_cps(v, len, &m), (int)len, "bit %#x",
			      fields[i].bit);
		zassert_equal(m.power_w, 300);
		present |= m.has_balance ? RADIANT_BLE_DEC_CPS_BALANCE : 0u;
		present |= m.has_acc_torque ? RADIANT_BLE_DEC_CPS_ACC_TORQUE : 0u;
		present |= m.has_wheel ? RADIANT_BLE_DEC_CPS_WHEEL : 0u;
		present |= m.has_crank ? RADIANT_BLE_DEC_CPS_CRANK : 0u;
		present |= m.has_extreme_force ? RADIANT_BLE_DEC_CPS_EXTREME_FORCE : 0u;
		present |= m.has_extreme_torque ? RADIANT_BLE_DEC_CPS_EXTREME_TORQUE : 0u;
		present |= m.has_extreme_angles ? RADIANT_BLE_DEC_CPS_EXTREME_ANGLES : 0u;
		present |= m.has_top_dead_spot ? RADIANT_BLE_DEC_CPS_TOP_DEAD_SPOT : 0u;
		present |= m.has_bottom_dead_spot ? RADIANT_BLE_DEC_CPS_BOTTOM_DEAD_SPOT : 0u;
		present |= m.has_acc_energy ? RADIANT_BLE_DEC_CPS_ACC_ENERGY : 0u;
		zassert_equal(present, fields[i].bit, "bit %#x", fields[i].bit);
		check_truncation(dec_cps, v, len, sizeof(m));
	}
}

ZTEST(radiant_ble_decode_cps, test_crank_only_typical_meter)
{
	/* What a crank-based meter sends most: power + crank data. 180 W,
	 * crank revs 1000, event 0x8000 (32 s). */
	const uint8_t v[] = { 0x20, 0x00, 0xB4, 0x00, 0xE8, 0x03, 0x00, 0x80 };
	struct radiant_ble_dec_cps m;

	zassert_equal(radiant_ble_decode_cps(v, sizeof(v), &m), 8);
	zassert_equal(m.power_w, 180);
	zassert_true(m.has_crank);
	zassert_equal(m.crank_revs, 1000);
	zassert_equal(m.crank_event_1024ths, 0x8000);
	zassert_false(m.has_wheel);
}

ZTEST(radiant_ble_decode_cps, test_field_order_balance_then_wheel)
{
	/* A field's position depends on the earlier flags: balance (1 byte)
	 * shifts the wheel data by one. */
	const uint8_t v[] = { 0x11, 0x00, 0x64, 0x00, 0x50, 0x01, 0x02, 0x03, 0x04, 0x00, 0x10 };
	struct radiant_ble_dec_cps m;

	zassert_equal(radiant_ble_decode_cps(v, sizeof(v), &m), 11);
	zassert_equal(m.balance_half_pct, 80);
	zassert_false(m.balance_ref_left);
	zassert_equal(m.wheel_revs, 0x04030201u);
	zassert_equal(m.wheel_event_2048ths, 0x1000);
}

ZTEST(radiant_ble_decode_cps, test_angle_extremes)
{
	/* Both 12-bit halves at their maximum, then max 0 / min 4095. */
	const uint8_t a[] = { 0x00, 0x01, 0x00, 0x00, 0xFF, 0xFF, 0xFF };
	const uint8_t b[] = { 0x00, 0x01, 0x00, 0x00, 0x00, 0xF0, 0xFF };
	struct radiant_ble_dec_cps m;

	zassert_equal(radiant_ble_decode_cps(a, sizeof(a), &m), 7);
	zassert_equal(m.angle_max_deg, 4095);
	zassert_equal(m.angle_min_deg, 4095);
	zassert_equal(radiant_ble_decode_cps(b, sizeof(b), &m), 7);
	zassert_equal(m.angle_max_deg, 0);
	zassert_equal(m.angle_min_deg, 4095);
}

ZTEST(radiant_ble_decode_cps, test_flag_only_bits)
{
	/* Balance reference, torque source and offset compensation are flags,
	 * not field gates: they add no bytes. */
	const uint8_t v[] = { 0x0A, 0x10, 0x64, 0x00 };
	struct radiant_ble_dec_cps m;

	zassert_equal(radiant_ble_decode_cps(v, sizeof(v), &m), 4);
	zassert_true(m.balance_ref_left);
	zassert_true(m.torque_crank_based);
	zassert_true(m.offset_compensation);
	zassert_false(m.has_balance);
	zassert_false(m.has_acc_torque);
}

ZTEST(radiant_ble_decode_cps, test_rfu_and_trailing_ignored)
{
	/* Bits 13..15 set (RFU), plus bytes after the declared fields. */
	const uint8_t v[] = { 0x00, 0xE0, 0x64, 0x00, 0x01, 0x02, 0x03 };
	struct radiant_ble_dec_cps m;

	zassert_equal(radiant_ble_decode_cps(v, sizeof(v), &m), 4);
	zassert_equal(m.flags, 0xE000);
	zassert_equal(m.power_w, 100);
	zassert_false(m.has_balance || m.has_acc_energy);
}

ZTEST(radiant_ble_decode_cps, test_null_arguments)
{
	struct radiant_ble_dec_cps m;

	zassert_equal(radiant_ble_decode_cps(NULL, 4, &m), -EINVAL);
	zassert_equal(radiant_ble_decode_cps(all_fields, 4, NULL), -EINVAL);
}

/* ── ROUND TRIP ─────────────────────────────────────────────────────────── */
/* radiant_ble_cps encode -> radiant_ble_decode_cps cases go here when the CPS
 * encoder (wip/ble-2) merges. */
