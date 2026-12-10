/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * radiant_ble_decode_hrs(), the Heart Rate Measurement (0x2A37, HRS 1.0
 * 3.1.1) decoder: hand-built vectors for what our encoder never sends (the
 * uint16 form of a small rate, Energy Expended, contact bit 1 without bit 2,
 * long RR runs, RFU bits) and the round trip against radiant_ble_hrs_encode().
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_decode.h>
#include <radiant/radiant_ble_hrs.h>

#include "decode_util.h"

ZTEST_SUITE(radiant_ble_decode_hrs, NULL, NULL, NULL, NULL, NULL);

/* ── SPEC VECTORS ───────────────────────────────────────────────────────── */

ZTEST(radiant_ble_decode_hrs, test_uint8_rate)
{
	const uint8_t v[] = { 0x00, 72 };
	struct radiant_ble_dec_hrs m;

	zassert_equal(radiant_ble_decode_hrs(v, sizeof(v), &m), 2);
	zassert_equal(m.bpm, 72);
	zassert_false(m.bpm_uint16);
	zassert_false(m.contact_supported);
	zassert_false(m.contact_detected);
	zassert_false(m.has_energy);
	zassert_false(m.has_rr);
	zassert_equal(m.rr_count, 0);
}

ZTEST(radiant_ble_decode_hrs, test_uint16_rate)
{
	/* 300 bpm needs the uint16 form ... */
	const uint8_t big[] = { 0x01, 0x2C, 0x01 };
	/* ... which a sensor may also use for a small rate (HRS allows it; our
	 * encoder never does). */
	const uint8_t small[] = { 0x01, 72, 0x00 };
	struct radiant_ble_dec_hrs m;

	zassert_equal(radiant_ble_decode_hrs(big, sizeof(big), &m), 3);
	zassert_equal(m.bpm, 300);
	zassert_true(m.bpm_uint16);
	zassert_equal(radiant_ble_decode_hrs(small, sizeof(small), &m), 3);
	zassert_equal(m.bpm, 72);
	zassert_true(m.bpm_uint16);
}

ZTEST(radiant_ble_decode_hrs, test_contact_status_bits)
{
	/* bits 2:1 -> supported, detected. 0b01 means "not supported", the
	 * same as 0b00 (HRS 1.0 Table 3.1). */
	static const struct {
		uint8_t flags;
		bool supp;
		bool det;
	} rows[] = {
		{ 0x00, false, false },
		{ 0x02, false, false },
		{ 0x04, true, false },
		{ 0x06, true, true },
	};
	struct radiant_ble_dec_hrs m;

	for (size_t i = 0; i < ARRAY_SIZE(rows); i++) {
		uint8_t v[] = { rows[i].flags, 60 };

		zassert_equal(radiant_ble_decode_hrs(v, sizeof(v), &m), 2);
		zassert_equal(m.contact_supported, rows[i].supp, "row %zu", i);
		zassert_equal(m.contact_detected, rows[i].det, "row %zu", i);
	}
}

ZTEST(radiant_ble_decode_hrs, test_energy_expended)
{
	const uint8_t u8[] = { 0x08, 80, 0x34, 0x12 };
	const uint8_t u16[] = { 0x09, 0x96, 0x00, 0xFF, 0xFF };
	struct radiant_ble_dec_hrs m;

	zassert_equal(radiant_ble_decode_hrs(u8, sizeof(u8), &m), 4);
	zassert_equal(m.bpm, 80);
	zassert_true(m.has_energy);
	zassert_equal(m.energy_kj, 0x1234);
	zassert_false(m.has_rr);

	/* uint16 rate, and the 0xFFFF a sensor holds on overflow. */
	zassert_equal(radiant_ble_decode_hrs(u16, sizeof(u16), &m), 5);
	zassert_equal(m.bpm, 150);
	zassert_true(m.has_energy);
	zassert_equal(m.energy_kj, 0xFFFF);
}

ZTEST(radiant_ble_decode_hrs, test_energy_and_rr_after_it)
{
	/* uint16 rate, contact, Energy Expended, then two RR-Intervals: the RR
	 * run starts after the energy field. */
	const uint8_t v[] = { 0x1F, 0x50, 0x00, 0x10, 0x27, 0x00, 0x04, 0x01, 0x03 };
	struct radiant_ble_dec_hrs m;

	zassert_equal(radiant_ble_decode_hrs(v, sizeof(v), &m), 9);
	zassert_equal(m.bpm, 80);
	zassert_true(m.contact_supported && m.contact_detected);
	zassert_equal(m.energy_kj, 10000);
	zassert_true(m.has_rr);
	zassert_equal(m.rr_count, 2);
	zassert_equal(radiant_ble_dec_hrs_rr(&m, 0), 1024);
	zassert_equal(radiant_ble_dec_hrs_rr(&m, 1), 769);
	zassert_equal(radiant_ble_dec_hrs_rr(&m, 2), 0, "past the end reads 0");
}

ZTEST(radiant_ble_decode_hrs, test_rr_runs)
{
	/* A full 20-byte payload: uint8 rate and nine intervals. */
	uint8_t v[20] = { 0x10, 120 };
	/* A long run at a large ATT MTU (247): 1 + 1 + 2 x 122. */
	uint8_t big[1 + 1 + 2 * 122] = { 0x10, 55 };
	struct radiant_ble_dec_hrs m;

	for (size_t i = 0; i < 9; i++) {
		v[2 + 2 * i] = (uint8_t)(500 + i);
		v[3 + 2 * i] = (uint8_t)((500 + i) >> 8);
	}
	zassert_equal(radiant_ble_decode_hrs(v, sizeof(v), &m), 20);
	zassert_equal(m.rr_count, 9);
	for (size_t i = 0; i < 9; i++) {
		zassert_equal(radiant_ble_dec_hrs_rr(&m, i), 500 + i, "rr %zu", i);
	}

	for (size_t i = 0; i < 122; i++) {
		uint16_t rr = (uint16_t)(0xFF00u + i);

		big[2 + 2 * i] = (uint8_t)rr;
		big[3 + 2 * i] = (uint8_t)(rr >> 8);
	}
	zassert_equal(radiant_ble_decode_hrs(big, sizeof(big), &m), (int)sizeof(big));
	zassert_equal(m.rr_count, 122);
	zassert_equal(radiant_ble_dec_hrs_rr(&m, 0), 0xFF00);
	zassert_equal(radiant_ble_dec_hrs_rr(&m, 121), 0xFF00 + 121);
	zassert_equal_ptr(m.rr_raw, &big[2], "intervals are read in place");
}

ZTEST(radiant_ble_decode_hrs, test_rr_malformed)
{
	/* Flag set, no interval. */
	const uint8_t none[] = { 0x10, 70 };
	/* Half an interval. */
	const uint8_t half[] = { 0x10, 70, 0x00 };
	/* One whole and one half. */
	const uint8_t odd[] = { 0x10, 70, 0x00, 0x04, 0x01 };
	/* The flag, Energy Expended present, then nothing after it. */
	const uint8_t after_energy[] = { 0x18, 70, 0x01, 0x00 };
	struct radiant_ble_dec_hrs m;

	memset(&m, 0xA5, sizeof(m));
	zassert_equal(radiant_ble_decode_hrs(none, sizeof(none), &m), -EMSGSIZE);
	zassert_true(all_zero(&m, sizeof(m)));
	zassert_equal(radiant_ble_decode_hrs(half, sizeof(half), &m), -EMSGSIZE);
	zassert_equal(radiant_ble_decode_hrs(odd, sizeof(odd), &m), -EMSGSIZE);
	zassert_equal(radiant_ble_decode_hrs(after_energy, sizeof(after_energy), &m),
		      -EMSGSIZE);
	zassert_false(m.has_rr);
	zassert_equal_ptr(m.rr_raw, NULL);
	zassert_equal(radiant_ble_dec_hrs_rr(&m, 0), 0);
}

ZTEST(radiant_ble_decode_hrs, test_truncated)
{
	const uint8_t e[] = { 0x00 };
	const uint8_t u16[] = { 0x01, 0x2C };
	const uint8_t energy[] = { 0x09, 0x96, 0x00, 0xFF };
	struct radiant_ble_dec_hrs m;

	zassert_equal(radiant_ble_decode_hrs(e, 0, &m), -EMSGSIZE);
	zassert_equal(radiant_ble_decode_hrs(e, 1, &m), -EMSGSIZE);
	zassert_equal(radiant_ble_decode_hrs(u16, sizeof(u16), &m), -EMSGSIZE);
	zassert_equal(radiant_ble_decode_hrs(energy, sizeof(energy), &m), -EMSGSIZE);

	/* Without RR the layout is fixed: every prefix fails. */
	check_truncation(dec_hrs, (const uint8_t[]){ 0x0F, 0x96, 0x00, 0x34, 0x12 }, 5,
			 sizeof(m));
}

ZTEST(radiant_ble_decode_hrs, test_rr_prefixes)
{
	/* With RR, a prefix that ends on an interval boundary is a valid,
	 * shorter measurement; one that ends mid-interval, or before the
	 * first, is not. */
	const uint8_t v[] = { 0x10, 70, 0x00, 0x04, 0x01, 0x04, 0x02, 0x04 };
	struct radiant_ble_dec_hrs m;

	for (size_t n = 0; n <= sizeof(v); n++) {
		int rc = radiant_ble_decode_hrs(v, n, &m);

		if (n >= 4u && (n % 2u) == 0u) {
			zassert_equal(rc, (int)n, "prefix %zu", n);
			zassert_equal(m.rr_count, (n - 2u) / 2u);
		} else {
			zassert_equal(rc, -EMSGSIZE, "prefix %zu", n);
		}
	}
}

ZTEST(radiant_ble_decode_hrs, test_rfu_bits_ignored)
{
	const uint8_t v[] = { 0xE6, 65 };
	struct radiant_ble_dec_hrs m;

	zassert_equal(radiant_ble_decode_hrs(v, sizeof(v), &m), 2);
	zassert_equal(m.flags, 0xE6);
	zassert_equal(m.bpm, 65);
	zassert_true(m.contact_detected);
	zassert_false(m.has_energy || m.has_rr);
}

ZTEST(radiant_ble_decode_hrs, test_trailing_bytes_ignored_without_rr)
{
	/* No RR flag: bytes after the declared fields are not RR-Intervals
	 * and are not counted. */
	const uint8_t v[] = { 0x00, 65, 0xAA, 0xBB, 0xCC };
	struct radiant_ble_dec_hrs m;

	zassert_equal(radiant_ble_decode_hrs(v, sizeof(v), &m), 2);
	zassert_false(m.has_rr);
}

ZTEST(radiant_ble_decode_hrs, test_null_arguments)
{
	const uint8_t v[] = { 0x00, 65 };
	struct radiant_ble_dec_hrs m;

	zassert_equal(radiant_ble_decode_hrs(NULL, 2, &m), -EINVAL);
	zassert_equal(radiant_ble_decode_hrs(v, sizeof(v), NULL), -EINVAL);
	zassert_equal(radiant_ble_dec_hrs_rr(NULL, 0), 0);
}

/* ── ROUND TRIP: radiant_ble_hrs_encode() ───────────────────────────────── */

ZTEST(radiant_ble_decode_hrs, test_roundtrip_encoder)
{
	static const uint16_t bpms[] = { 0, 1, 72, 254, 255, 256, 300, 0xFFFF };
	static const size_t caps[] = { 3, 4, 20, 64, 244 };
	uint16_t rr[16];
	uint8_t buf[244];
	struct radiant_ble_dec_hrs m;
	unsigned int cases = 0;

	for (size_t i = 0; i < ARRAY_SIZE(rr); i++) {
		rr[i] = (uint16_t)(700u + 37u * i);
	}
	for (size_t b = 0; b < ARRAY_SIZE(bpms); b++) {
		for (unsigned int contact = 0; contact < 4; contact++) {
			for (size_t n = 0; n <= ARRAY_SIZE(rr); n++) {
				for (size_t c = 0; c < ARRAY_SIZE(caps); c++) {
					struct radiant_ble_hrs_meas in = {
						.bpm = bpms[b],
						.contact_supported = (contact & 1u) != 0u,
						.contact_detected = (contact & 2u) != 0u,
						.rr = rr,
						.rr_count = n,
					};
					size_t written = 0;
					int len = radiant_ble_hrs_encode(&in, buf, caps[c],
									 &written);

					if (len < 0) {
						/* Too small for the rate: nothing
						 * to decode. */
						zassert_true(caps[c] < 3u);
						continue;
					}
					zassert_equal(radiant_ble_decode_hrs(buf, (size_t)len, &m),
						      len);
					zassert_equal(m.bpm, in.bpm);
					zassert_equal(m.bpm_uint16, in.bpm > 255u);
					zassert_equal(m.contact_supported, in.contact_supported);
					zassert_equal(m.contact_detected,
						      in.contact_supported &&
							      in.contact_detected);
					zassert_false(m.has_energy);
					zassert_equal(m.has_rr, written > 0u);
					zassert_equal(m.rr_count, written);
					for (size_t k = 0; k < written; k++) {
						zassert_equal(radiant_ble_dec_hrs_rr(&m, k),
							      rr[k]);
					}
					cases++;
				}
			}
		}
	}
	zassert_true(cases > 500u);
}
