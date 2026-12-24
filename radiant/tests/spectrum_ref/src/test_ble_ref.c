/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The BLE reference frame of spectrum_tx (ble_ref.h). The whitening sequences
 * are from the Core Specification's shift register run position by position
 * (Vol 6 Part B 3.2), not from the code under test.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "ble_ref.h"

ZTEST(ble_ref, test_channel_index)
{
	static const struct { uint8_t rf, ch; } t[] = {
		{2, 37}, {4, 0}, {24, 10}, {26, 38}, {28, 11}, {56, 25}, {57, 25}, {78, 36}, {80, 39},
	};

	for (size_t i = 0; i < ARRAY_SIZE(t); i++) {
		zassert_equal(ble_ref_channel(t[i].rf), t[i].ch, "rf %u", t[i].rf);
	}
}

ZTEST(ble_ref, test_whitening_sequence)
{
	static const struct { uint8_t ch, seq[BLE_REF_BODY_LEN]; } t[] = {
		{37, {0x8D, 0xD2, 0x57, 0xA1, 0x3D, 0xA7, 0x66, 0xB0, 0x75, 0x31, 0x11}},
		{38, {0xD6, 0xC5, 0x44, 0x20, 0x59, 0xDE, 0xE1, 0x8F, 0x1B, 0xA5, 0xAF}},
		{39, {0x1F, 0x37, 0x4A, 0x5F, 0x85, 0xF6, 0x9C, 0x9A, 0xC1, 0xD6, 0xC5}},
		{26, {0x0A, 0xED, 0x39, 0x35, 0x83, 0xAD, 0x8B, 0x89, 0x40, 0xB2, 0xBC}},
	};

	for (size_t i = 0; i < ARRAY_SIZE(t); i++) {
		uint8_t b[BLE_REF_BODY_LEN] = {0};

		ble_ref_whiten(b, sizeof(b), t[i].ch);
		zassert_mem_equal(b, t[i].seq, sizeof(b), "channel %u", t[i].ch);
	}
}

/* On the air: 0x8E89BED6 and the whitened bytes, each lowest bit first. */
ZTEST(ble_ref, test_frame_bytes)
{
	static const uint8_t want_addr[BLE_REF_ADDR_LEN] = {0x6B, 0x7D, 0x91, 0x71};
	uint8_t rand[BLE_REF_RAND_LEN];
	uint8_t addr[BLE_REF_ADDR_LEN];
	uint8_t body[BLE_REF_BODY_LEN];

	for (uint8_t i = 0; i < sizeof(rand); i++) {
		rand[i] = (uint8_t)(0x11u * i);
	}
	ble_ref_build(80, rand, addr, body);
	zassert_mem_equal(addr, want_addr, sizeof(addr));
	for (size_t i = 0; i < sizeof(body); i++) {
		body[i] = ble_ref_rev8(body[i]);
	}
	ble_ref_whiten(body, sizeof(body), 39);
	zassert_equal(body[0], 0x42);
	zassert_equal(body[1], sizeof(rand));
	zassert_mem_equal(&body[2], rand, sizeof(rand));
}

/* The same bytes on the air as an ANT broadcast: address and body, 5 + 10. */
ZTEST(ble_ref, test_same_airtime_as_ant)
{
	zassert_equal(ble_ref_fmt.addr_len + ble_ref_fmt.body_len, 15);
	zassert_equal(ble_ref_fmt.crc.width_bits, 16);
}

ZTEST_SUITE(ble_ref, NULL, NULL, NULL, NULL, NULL);
