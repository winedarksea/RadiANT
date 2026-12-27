/* SPDX-License-Identifier: Apache-2.0 */
/* The attribute server: every request, and what is wrong with a request. */

#include <string.h>

#include <zephyr/ztest.h>

#include "ble_ftms.h"
#include "peer.h"

static const struct ble_att_attr table[] = {
	BLE_ATT_SERVICE(0x1800u),
	BLE_ATT_CHAR(0x2A00u, BLE_ATT_READ),
	BLE_ATT_CHAR(0x2A29u, BLE_ATT_READ), /* 22 bytes, the longest */
	BLE_ATT_SERVICE(0x180Au),
	BLE_FTMS_ATTRIBUTES,
};

static uint8_t read_value(uint16_t uuid, uint8_t *out)
{
	switch (uuid) {
	case 0x2A00u:
		memcpy(out, "Tester", 6);
		return 6u;
	case 0x2A29u:
		memcpy(out, "0123456789abcdefghijkl", 22);
		return 22u;
	default:
		return ble_ftms_read(uuid, out);
	}
}

const struct ble_att_server peer_server = {
	.table = table,
	.count = ARRAY_SIZE(table),
	.read = read_value,
	.write = ble_ftms_write,
	.indication = ble_ftms_indication,
	.notification = ble_ftms_notification,
	.closed = ble_ftms_closed,
};

uint32_t peer_random(void)
{
	static uint32_t x = 2463534242u;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return x;
}

/* One request; the answer is checked for its length, and that nothing was
 * written behind its 23 bytes. */
static uint8_t out[BLE_ATT_MTU + 8u];

static uint8_t ask(const uint8_t *in, uint8_t len)
{
	uint8_t n;

	memset(out, 0xEE, sizeof(out));
	n = ble_att_request(in, len, out);
	zassert_true(n <= BLE_ATT_MTU, "%u bytes", n);
	for (size_t i = BLE_ATT_MTU; i < sizeof(out); i++) {
		zassert_equal(out[i], 0xEE, "wrote behind the packet");
	}
	return n;
}

#define ASK(...) ask((const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}))

static void expect_error(uint8_t n, uint8_t op, uint16_t h, uint8_t why)
{
	const uint8_t want[5] = {0x01, op, (uint8_t)h, (uint8_t)(h >> 8), why};

	zassert_equal(n, 5u, "length %u", n);
	zassert_mem_equal(out, want, 5, "error %02x at %u for %02x", out[4], out[2], out[1]);
}

uint8_t peer_write(uint16_t h, const uint8_t *v, uint8_t len)
{
	uint8_t in[BLE_ATT_MTU] = {0x12, (uint8_t)h, (uint8_t)(h >> 8)};
	uint8_t n;

	if (len != 0u) {
		memcpy(&in[3], v, len);
	}
	n = ask(in, 3u + len);
	if (n == 1u) {
		zassert_equal(out[0], 0x13);
		return 0u;
	}
	zassert_equal(n, 5u);
	zassert_equal(out[0], 0x01);
	return out[4];
}

uint8_t peer_next(uint8_t *to)
{
	return ble_att_outgoing(to);
}

static void before(void *f)
{
	ARG_UNUSED(f);
	peer_reset();
}

ZTEST_SUITE(ble_att, NULL, NULL, before, NULL, NULL);

ZTEST(ble_att, test_table_is_where_the_tests_think)
{
	zassert_equal(ARRAY_SIZE(table), H_LAST);
	zassert_equal(table[H_BIKE - 1].type, 0x2AD2u);
	zassert_equal(table[H_TRAINING - 1].type, 0x2AD3u);
	zassert_equal(table[H_CP - 1].type, 0x2AD9u);
	zassert_equal(table[H_STATUS_CFG - 1].type, 0x2902u);
}

ZTEST(ble_att, test_too_many_client_configurations_are_refused)
{
	static const struct ble_att_attr many[] = {
		BLE_ATT_CLIENT_CONFIG(BLE_ATT_NOTIFY), BLE_ATT_CLIENT_CONFIG(BLE_ATT_NOTIFY),
		BLE_ATT_CLIENT_CONFIG(BLE_ATT_NOTIFY), BLE_ATT_CLIENT_CONFIG(BLE_ATT_NOTIFY),
		BLE_ATT_CLIENT_CONFIG(BLE_ATT_NOTIFY),
	};
	struct ble_att_server s = peer_server;

	zassert_true(ble_att_init(&s));
	s.table = many;
	s.count = 4u;
	zassert_true(ble_att_init(&s));
	s.count = 5u;
	zassert_false(ble_att_init(&s));
}

ZTEST(ble_att, test_mtu_stays_23)
{
	zassert_equal(ASK(0x02, 0x05, 0x02), 3u);
	zassert_mem_equal(out, ((uint8_t[]){0x03, 23, 0}), 3);
}

ZTEST(ble_att, test_services_with_their_ends)
{
	/* Read By Group Type, from 1: three services, 6 bytes each, in one packet. */
	zassert_equal(ASK(0x10, 1, 0, 0xFF, 0xFF, 0x00, 0x28), 2u + 3u * 6u);
	zassert_mem_equal(out, ((uint8_t[]){0x11, 6, 1, 0, 5, 0, 0x00, 0x18, 6, 0, 6, 0, 0x0A,
					    0x18, 7, 0, 25, 0, 0x26, 0x18}), 20);
	expect_error(ASK(0x10, 26, 0, 0xFF, 0xFF, 0x00, 0x28), 0x10, 26, 0x0A);
	/* Only services are groups. */
	expect_error(ASK(0x10, 1, 0, 0xFF, 0xFF, 0x03, 0x28), 0x10, 1, 0x10);
}

ZTEST(ble_att, test_one_service_by_its_uuid)
{
	zassert_equal(ASK(0x06, 1, 0, 0xFF, 0xFF, 0x00, 0x28, 0x26, 0x18), 5u);
	zassert_mem_equal(out, ((uint8_t[]){0x07, 7, 0, 25, 0}), 5);
	expect_error(ASK(0x06, 1, 0, 0xFF, 0xFF, 0x00, 0x28, 0x0D, 0x18), 0x06, 1, 0x0A);
	expect_error(ASK(0x06, 1, 0, 0xFF, 0xFF, 0x00, 0x28), 0x06, 1, 0x0A);
	/* The range ends before it. */
	expect_error(ASK(0x06, 1, 0, 6, 0, 0x00, 0x28, 0x26, 0x18), 0x06, 1, 0x0A);
}

ZTEST(ble_att, test_all_characteristics_as_a_client_finds_them)
{
	uint16_t from = H_FTMS;
	unsigned int found = 0u;

	/* As a client does it: on from the last handle until "not found". */
	for (;;) {
		uint8_t n = ASK(0x08, (uint8_t)from, 0, H_LAST, 0, 0x03, 0x28);

		if (out[0] == 0x01) {
			expect_error(n, 0x08, from, 0x0A);
			break;
		}
		zassert_equal(out[1], 7u);
		zassert_equal((n - 2u) % 7u, 0u);
		for (uint8_t i = 2u; i < n; i += 7u) {
			uint16_t value_at = out[i + 3u];

			/* The value follows its declaration, and has its type. */
			zassert_equal(value_at, out[i] + 1u);
			zassert_equal(table[value_at - 1u].type, out[i + 5u] | out[i + 6u] << 8);
			zassert_equal(table[value_at - 1u].props, out[i + 2u]);
			from = value_at;
			found++;
		}
	}
	zassert_equal(found, 7u);
}

ZTEST(ble_att, test_read_by_type_values)
{
	zassert_equal(ASK(0x08, 1, 0, 0xFF, 0xFF, 0x00, 0x2A), 10u);
	zassert_mem_equal(out, "\x09\x08\x03\x00Tester", 10);
	/* 19 bytes of a longer value: all that fits. */
	zassert_equal(ASK(0x08, 1, 0, 0xFF, 0xFF, 0x29, 0x2A), 23u);
	zassert_equal(out[1], 21u);
	zassert_mem_equal(&out[4], "0123456789abcdefghi", 19);
	/* One that cannot be read is an error at its own handle. */
	expect_error(ASK(0x08, 1, 0, 0xFF, 0xFF, 0xD2, 0x2A), 0x08, H_BIKE, 0x02);
	/* A type of 16 bytes: the table has none. */
	expect_error(ASK(0x08, 1, 0, 0xFF, 0xFF, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
			 16), 0x08, 1, 0x0A);
}

ZTEST(ble_att, test_find_information)
{
	zassert_equal(ASK(0x04, 11, 0, 12, 0), 10u);
	zassert_mem_equal(out, ((uint8_t[]){0x05, 1, 11, 0, 0xD2, 0x2A, 12, 0, 0x02, 0x29}), 10);
	/* Five to a packet. */
	zassert_equal(ASK(0x04, 1, 0, 0xFF, 0xFF), 22u);
	expect_error(ASK(0x04, 26, 0, 0xFF, 0xFF), 0x04, 26, 0x0A);
}

ZTEST(ble_att, test_read_and_read_blob)
{
	zassert_equal(ASK(0x0A, H_LONG, 0), 23u);
	zassert_mem_equal(&out[1], "0123456789abcdefghijkl", 22);
	/* A client that got 22 bytes asks for the rest: there is none. */
	zassert_equal(ASK(0x0C, H_LONG, 0, 22, 0), 1u);
	zassert_equal(out[0], 0x0D);
	zassert_equal(ASK(0x0C, H_LONG, 0, 20, 0), 3u);
	zassert_mem_equal(&out[1], "kl", 2);
	expect_error(ASK(0x0C, H_LONG, 0, 23, 0), 0x0C, H_LONG, 0x07);
	expect_error(ASK(0x0C, H_LONG, 0, 0, 1), 0x0C, H_LONG, 0x07);
	expect_error(ASK(0x0A, H_BIKE, 0), 0x0A, H_BIKE, 0x02);
	expect_error(ASK(0x0A, H_CP, 0), 0x0A, H_CP, 0x02);
}

ZTEST(ble_att, test_bad_handles)
{
	static const uint8_t one[] = {0x0A, 0x0C, 0x12};
	static const uint8_t two[] = {0x04, 0x06, 0x08, 0x10};

	ARRAY_FOR_EACH(one, i) {
		expect_error(ASK(one[i], 0, 0, 0, 0), one[i], 0, 0x01);
		expect_error(ASK(one[i], 26, 0, 0, 0), one[i], 26, 0x01);
		expect_error(ASK(one[i], 1, 1, 0, 0), one[i], 257, 0x01);
	}
	ARRAY_FOR_EACH(two, i) {
		expect_error(ASK(two[i], 0, 0, 5, 0, 0x00, 0x28), two[i], 0, 0x01);
		expect_error(ASK(two[i], 5, 0, 4, 0, 0x00, 0x28), two[i], 5, 0x01);
	}
}

ZTEST(ble_att, test_short_requests)
{
	static const uint8_t shortest[][2] = {{0x02, 3}, {0x04, 5}, {0x06, 7}, {0x08, 7},
					      {0x0A, 3}, {0x0C, 5}, {0x10, 7}, {0x12, 3}};

	ARRAY_FOR_EACH(shortest, i) {
		const uint8_t in[23] = {shortest[i][0], 1, 0, 9, 0};

		for (uint8_t len = 1u; len < shortest[i][1]; len++) {
			expect_error(ask(in, len), in[0], 0, 0x04);
		}
	}
}

ZTEST(ble_att, test_unknown_requests_and_commands)
{
	/* Read Multiple, Prepare Write, Execute Write: not served. */
	expect_error(ASK(0x0E, 1, 0, 2, 0), 0x0E, 0, 0x06);
	expect_error(ASK(0x16, 1, 0, 0, 0, 1), 0x16, 0, 0x06);
	expect_error(ASK(0x18, 1), 0x18, 0, 0x06);
	expect_error(ASK(0x3E), 0x3E, 0, 0x06);
	/* Write Command, Signed Write Command, an unknown command, and a
	 * server's own packets: never answered. */
	zassert_equal(ASK(0x52, H_BIKE_CFG, 0, 1, 0), 0u);
	zassert_equal(ASK(0xD2, H_BIKE_CFG, 0, 1, 0), 0u);
	zassert_equal(ASK(0x7E), 0u);
	zassert_equal(ASK(0x0B, 1), 0u);
	zassert_equal(ASK(0x1B, 1, 0, 1), 0u);
	zassert_false(ble_att_wants(0x2AD2u, BLE_ATT_NOTIFY));
}

ZTEST(ble_att, test_client_configuration)
{
	static const uint8_t on[] = {1, 0}, ind[] = {2, 0}, off[] = {0, 0}, odd[] = {1, 1};

	zassert_equal(peer_write(H_BIKE_CFG, on, 2), 0u);
	zassert_true(ble_att_wants(0x2AD2u, BLE_ATT_NOTIFY));
	/* Each its own. */
	zassert_false(ble_att_wants(0x2ADAu, BLE_ATT_NOTIFY));
	zassert_false(ble_att_wants(0x2AD9u, BLE_ATT_INDICATE));
	zassert_equal(ASK(0x0A, H_BIKE_CFG, 0), 3u);
	zassert_equal(out[1], 1u);
	/* It cannot indicate, nor the Control Point notify. */
	zassert_equal(peer_write(H_BIKE_CFG, ind, 2), 0x13);
	zassert_equal(peer_write(H_CP_CFG, on, 2), 0x13);
	zassert_equal(peer_write(H_BIKE_CFG, odd, 2), 0x13);
	zassert_equal(peer_write(H_BIKE_CFG, on, 1), 0x0D);
	zassert_true(ble_att_wants(0x2AD2u, BLE_ATT_NOTIFY), "a refused write changed it");
	zassert_equal(peer_write(H_BIKE_CFG, off, 2), 0u);
	zassert_false(ble_att_wants(0x2AD2u, BLE_ATT_NOTIFY));
	/* The next client starts with none. */
	zassert_equal(peer_write(H_CP_CFG, ind, 2), 0u);
	ble_att_closed();
	zassert_false(ble_att_wants(0x2AD9u, BLE_ATT_INDICATE));
}

ZTEST(ble_att, test_what_cannot_be_written)
{
	static const uint8_t v[] = {1, 0};

	zassert_equal(peer_write(H_GAP, v, 2), 0x03);
	zassert_equal(peer_write(H_NAME, v, 2), 0x03);
	zassert_equal(peer_write(H_NAME - 1, v, 2), 0x03);
	zassert_equal(peer_write(H_CP - 1, v, 2), 0x03); /* its declaration */
	zassert_equal(peer_write(H_BIKE, v, 2), 0x03);
}

/* A stranger's packets. The sanitizers and ask() are the check. */
ZTEST(ble_att, test_random_requests)
{
	for (unsigned int i = 0u; i < 300000u; i++) {
		uint8_t in[BLE_ATT_MTU];
		uint8_t len = 1u + peer_random() % sizeof(in);
		uint8_t sent[BLE_ATT_MTU];

		for (uint8_t k = 0u; k < len; k++) {
			in[k] = (uint8_t)peer_random();
		}
		if ((peer_random() & 3u) != 0u) { /* mostly near the truth */
			in[0] = (uint8_t)(peer_random() % 0x20u);
			if (len > 2u) {
				in[1] %= H_LAST + 2u;
				in[2] = 0u;
			}
		}
		/* A copy of its own size: reading past it is caught. */
		uint8_t exact[len];

		memcpy(exact, in, len);
		(void)ask(exact, len);
		ble_ftms_poll(i);
		zassert_true(peer_next(sent) <= BLE_ATT_MTU);
	}
}
