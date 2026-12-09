/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * radiant_ble_hrs_encode(), the pure HRS 1.0 Heart Rate Measurement encoder:
 * flags (format, contact support vs status, never Energy Expended),
 * RR-Interval packing, and the ATT MTU cap that sends the OLDEST intervals and
 * leaves the rest for the next notification (HRS 1.0 3.1.1.5).
 *
 * Moved here from apps/hrm_ble/tests/publish with radiant_sensor_hr.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_hrs.h>

ZTEST_SUITE(radiant_hrs_encode, NULL, NULL, NULL, NULL, NULL);

ZTEST(radiant_hrs_encode, test_contact_support_vs_status)
{
	struct radiant_ble_hrs_meas m = { .bpm = 72 };
	uint8_t buf[20];

	/* Not supported: both bits 0, whatever "detected" says. */
	m.contact_supported = false;
	m.contact_detected = true;
	zassert_equal(radiant_ble_hrs_encode(&m, buf, sizeof(buf), NULL), 2);
	zassert_equal(buf[0], 0x00);
	zassert_equal(buf[1], 72);

	/* Supported, detected: bits 2 and 1. */
	m.contact_supported = true;
	zassert_equal(radiant_ble_hrs_encode(&m, buf, sizeof(buf), NULL), 2);
	zassert_equal(buf[0], RADIANT_BLE_HRS_FLAG_CONTACT_SUPP | RADIANT_BLE_HRS_FLAG_CONTACT);

	/* Supported, not detected: bit 2 only. */
	m.contact_detected = false;
	zassert_equal(radiant_ble_hrs_encode(&m, buf, sizeof(buf), NULL), 2);
	zassert_equal(buf[0], RADIANT_BLE_HRS_FLAG_CONTACT_SUPP);
}

ZTEST(radiant_hrs_encode, test_rate_format)
{
	struct radiant_ble_hrs_meas m = { .bpm = 255 };
	uint8_t buf[20];

	zassert_equal(radiant_ble_hrs_encode(&m, buf, sizeof(buf), NULL), 2);
	zassert_equal(buf[0] & RADIANT_BLE_HRS_FLAG_UINT16, 0);
	zassert_equal(buf[1], 255);

	m.bpm = 0x0123;
	zassert_equal(radiant_ble_hrs_encode(&m, buf, sizeof(buf), NULL), 3);
	zassert_equal(buf[0] & RADIANT_BLE_HRS_FLAG_UINT16, RADIANT_BLE_HRS_FLAG_UINT16);
	zassert_equal(buf[1], 0x23);
	zassert_equal(buf[2], 0x01);

	/* "No reading" is a rate of 0, UINT8. */
	m.bpm = 0;
	zassert_equal(radiant_ble_hrs_encode(&m, buf, sizeof(buf), NULL), 2);
	zassert_equal(buf[1], 0);
}

ZTEST(radiant_hrs_encode, test_rr_packing)
{
	const uint16_t rr[] = { 0x0355, 0x0401, 0x03FF };
	struct radiant_ble_hrs_meas m = { .bpm = 72, .rr = rr, .rr_count = 3 };
	uint8_t buf[20];
	size_t written;

	zassert_equal(radiant_ble_hrs_encode(&m, buf, sizeof(buf), &written), 8);
	zassert_equal(written, 3);
	zassert_equal(buf[0], RADIANT_BLE_HRS_FLAG_RR);
	/* Little-endian, oldest first. */
	zassert_equal(buf[2], 0x55);
	zassert_equal(buf[3], 0x03);
	zassert_equal(buf[4], 0x01);
	zassert_equal(buf[5], 0x04);
	zassert_equal(buf[6], 0xFF);
	zassert_equal(buf[7], 0x03);

	/* No intervals: no RR flag. */
	m.rr_count = 0;
	zassert_equal(radiant_ble_hrs_encode(&m, buf, sizeof(buf), &written), 2);
	zassert_equal(written, 0);
	zassert_equal(buf[0] & RADIANT_BLE_HRS_FLAG_RR, 0);
}

ZTEST(radiant_hrs_encode, test_mtu_cap_sends_oldest)
{
	uint16_t rr[12];
	struct radiant_ble_hrs_meas m = { .bpm = 72, .rr = rr, .rr_count = 12 };
	uint8_t buf[RADIANT_BLE_HRS_DEFAULT_PAYLOAD];
	size_t written;
	int len;

	for (unsigned int i = 0; i < 12; i++) {
		rr[i] = (uint16_t)(1000 + i);
	}

	/* 20 bytes: flags + UINT8 rate + 9 intervals, the OLDEST 9 (HRS 1.0
	 * 3.1.1.5: the rest go in the next notification). */
	len = radiant_ble_hrs_encode(&m, buf, sizeof(buf), &written);
	zassert_equal(len, 20);
	zassert_equal(written, 9);
	for (unsigned int i = 0; i < 9; i++) {
		uint16_t v = (uint16_t)(buf[2 + 2 * i] | (buf[3 + 2 * i] << 8));

		zassert_equal(v, rr[i], "slot %u", i);
	}

	/* UINT16 rate costs one interval. */
	m.bpm = 300;
	len = radiant_ble_hrs_encode(&m, buf, sizeof(buf), &written);
	zassert_equal(len, 19);
	zassert_equal(written, 8);
	zassert_equal((uint16_t)(buf[3] | (buf[4] << 8)), rr[0]);
	zassert_equal((uint16_t)(buf[17] | (buf[18] << 8)), rr[7]);

	/* Room for the rate only: the rate still goes, with no RR flag. */
	m.bpm = 72;
	len = radiant_ble_hrs_encode(&m, buf, 3, &written);
	zassert_equal(len, 2);
	zassert_equal(written, 0);
	zassert_equal(buf[0] & RADIANT_BLE_HRS_FLAG_RR, 0);

	/* Not even the rate. */
	zassert_equal(radiant_ble_hrs_encode(&m, buf, 1, &written), -ENOMEM);
	m.bpm = 300;
	zassert_equal(radiant_ble_hrs_encode(&m, buf, 2, &written), -ENOMEM);
}

ZTEST(radiant_hrs_encode, test_never_energy_expended)
{
	uint16_t rr[30];
	struct radiant_ble_hrs_meas m = { .rr = rr };
	uint8_t buf[64];

	memset(rr, 0xAB, sizeof(rr));
	for (unsigned int bpm = 0; bpm <= 300; bpm += 25) {
		for (unsigned int bits = 0; bits < 4; bits++) {
			m.bpm = (uint16_t)bpm;
			m.contact_supported = (bits & 1u) != 0u;
			m.contact_detected = (bits & 2u) != 0u;
			m.rr_count = bits * 7u;
			zassert_true(radiant_ble_hrs_encode(&m, buf, sizeof(buf), NULL) > 0);
			zassert_equal(buf[0] & RADIANT_BLE_HRS_FLAG_ENERGY, 0);
			zassert_equal(buf[0] & 0xE0, 0, "reserved bits");
		}
	}
}

ZTEST(radiant_hrs_encode, test_invalid_args)
{
	struct radiant_ble_hrs_meas m = { .bpm = 72, .rr = NULL, .rr_count = 1 };
	uint8_t buf[20];
	size_t written = 99;

	zassert_equal(radiant_ble_hrs_encode(NULL, buf, sizeof(buf), &written), -EINVAL);
	zassert_equal(written, 0);
	zassert_equal(radiant_ble_hrs_encode(&m, NULL, sizeof(buf), NULL), -EINVAL);
	zassert_equal(radiant_ble_hrs_encode(&m, buf, sizeof(buf), NULL), -EINVAL);
}

