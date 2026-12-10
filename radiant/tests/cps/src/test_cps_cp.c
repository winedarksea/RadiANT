/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The Cycling Power Control Point decision table (CPS 1.1, 0x2A66): the ATT
 * errors (0xFE, 0xFD), the common procedures through radiant_ble_sc's CPS
 * dialect, and this layer's Set/Request Crank Length and Start Offset
 * Compensation; every other op code Op Code Not Supported. Responses are
 * [0x20, request op, result, params].
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_cps.h>

static const uint8_t locs[] = { RADIANT_BLE_SC_LOC_LEFT_CRANK, RADIANT_BLE_SC_LOC_RIGHT_CRANK,
				RADIANT_BLE_SC_LOC_SPIDER };

static const struct radiant_ble_cps_sensor full = {
	.features = RADIANT_BLE_CPS_F_CRANK | RADIANT_BLE_CPS_F_ENERGY |
		    RADIANT_BLE_CPS_F_OFFSET_COMP | RADIANT_BLE_CPS_F_MULTI_LOCATION |
		    RADIANT_BLE_CPS_F_CRANK_LENGTH | RADIANT_BLE_CPS_F_WHEEL,
	.locations = locs,
	.n_locations = sizeof(locs),
};

static const struct radiant_ble_cps_sensor bare = {
	.features = RADIANT_BLE_CPS_F_CRANK,
	.locations = locs,
	.n_locations = 1u,
};

static struct radiant_ble_cps_cp_decision decide(const struct radiant_ble_cps_sensor *s,
						 const uint8_t *d, size_t n)
{
	return radiant_ble_cps_cp_decide(s, d, n, true, false);
}

/* The response bytes of a decision whose action (if any) succeeded. */
static int respond(const struct radiant_ble_cps_sensor *s,
		   const struct radiant_ble_cps_cp_decision *dec, uint16_t value, uint8_t *buf)
{
	return radiant_ble_cps_cp_respond(s, dec, value, buf, RADIANT_BLE_CPS_CP_RSP_MAX);
}

static void expect_rsp(const struct radiant_ble_cps_sensor *s, const uint8_t *req, size_t n,
		       const uint8_t *want, size_t want_n)
{
	struct radiant_ble_cps_cp_decision dec = decide(s, req, n);
	uint8_t buf[RADIANT_BLE_CPS_CP_RSP_MAX];

	zassert_equal(dec.att_err, 0u);
	zassert_equal(respond(s, &dec, 0u, buf), (int)want_n, "op 0x%02x", req[0]);
	zassert_mem_equal(buf, want, want_n, "op 0x%02x", req[0]);
}

ZTEST(cps_cp, test_att_errors)
{
	static const uint8_t req[] = { RADIANT_BLE_CPS_OP_START_OFFSET_COMP };
	struct radiant_ble_cps_cp_decision dec;
	uint8_t buf[RADIANT_BLE_CPS_CP_RSP_MAX];

	dec = radiant_ble_cps_cp_decide(&full, req, 0u, true, false);
	zassert_equal(dec.att_err, RADIANT_BLE_ATT_INVALID_ATT_LEN);
	dec = radiant_ble_cps_cp_decide(&full, req, 1u, true, true);
	zassert_equal(dec.att_err, 0xFE, "procedure already in progress");
	dec = radiant_ble_cps_cp_decide(&full, req, 1u, false, false);
	zassert_equal(dec.att_err, 0xFD, "CCCD improperly configured");
	zassert_equal(dec.action, RADIANT_BLE_CPS_ACT_NONE);
	zassert_equal(radiant_ble_cps_cp_respond(&full, &dec, 0u, buf, sizeof(buf)), -EINVAL);
	dec = radiant_ble_cps_cp_decide(NULL, req, 1u, true, false);
	zassert_not_equal(dec.att_err, 0u);
}

ZTEST(cps_cp, test_set_cumulative_needs_wheel_data)
{
	static const uint8_t req[] = { 0x01, 0x10, 0x27, 0x00, 0x00 };
	static const uint8_t refused[] = { 0x20, 0x01, 0x02 };
	struct radiant_ble_cps_cp_decision dec;

	expect_rsp(&bare, req, sizeof(req), refused, sizeof(refused));
	dec = decide(&full, req, sizeof(req));
	zassert_equal(dec.action, RADIANT_BLE_CPS_ACT_SET_CUMULATIVE);
	zassert_equal(dec.cumulative, 10000u);
}

ZTEST(cps_cp, test_locations)
{
	static const uint8_t upd[] = { 0x02, RADIANT_BLE_SC_LOC_SPIDER };
	static const uint8_t bad[] = { 0x02, RADIANT_BLE_SC_LOC_CHEST };
	static const uint8_t req[] = { 0x03 };
	static const uint8_t list[] = { 0x20, 0x03, 0x01, RADIANT_BLE_SC_LOC_LEFT_CRANK,
					RADIANT_BLE_SC_LOC_RIGHT_CRANK, RADIANT_BLE_SC_LOC_SPIDER };
	static const uint8_t invalid[] = { 0x20, 0x02, 0x03 };
	static const uint8_t not_sup_upd[] = { 0x20, 0x02, 0x02 };
	static const uint8_t not_sup_req[] = { 0x20, 0x03, 0x02 };
	struct radiant_ble_cps_cp_decision dec = decide(&full, upd, sizeof(upd));

	zassert_equal(dec.action, RADIANT_BLE_CPS_ACT_SET_LOCATION);
	zassert_equal(dec.location, RADIANT_BLE_SC_LOC_SPIDER);
	expect_rsp(&full, bad, sizeof(bad), invalid, sizeof(invalid));
	expect_rsp(&full, req, sizeof(req), list, sizeof(list));
	expect_rsp(&bare, upd, sizeof(upd), not_sup_upd, sizeof(not_sup_upd));
	expect_rsp(&bare, req, sizeof(req), not_sup_req, sizeof(not_sup_req));
}

ZTEST(cps_cp, test_set_crank_length)
{
	static const uint8_t req[] = { 0x04, 0x59, 0x01 }; /* 345 = 172.5 mm */
	static const uint8_t ok[] = { 0x20, 0x04, 0x01 };
	static const uint8_t low[] = { 0x04, 0xDB, 0x00 }; /* 219 */
	static const uint8_t high[] = { 0x04, 0xDA, 0x01 }; /* 474 */
	static const uint8_t short_req[] = { 0x04, 0x59 };
	static const uint8_t invalid[] = { 0x20, 0x04, 0x03 };
	static const uint8_t not_sup[] = { 0x20, 0x04, 0x02 };
	struct radiant_ble_cps_cp_decision dec = decide(&full, req, sizeof(req));
	uint8_t buf[RADIANT_BLE_CPS_CP_RSP_MAX];

	zassert_equal(dec.action, RADIANT_BLE_CPS_ACT_SET_CRANK_LENGTH);
	zassert_equal(dec.crank_length, 345u);
	zassert_equal(respond(&full, &dec, 0u, buf), 3);
	zassert_mem_equal(buf, ok, sizeof(ok));
	/* The action failed: its mapped result, no parameter. */
	dec.result = radiant_ble_sc_result_for(-EIO);
	zassert_equal(respond(&full, &dec, 0u, buf), 3);
	zassert_equal(buf[2], RADIANT_BLE_SC_RESULT_OPERATION_FAILED);

	expect_rsp(&full, low, sizeof(low), invalid, sizeof(invalid));
	expect_rsp(&full, high, sizeof(high), invalid, sizeof(invalid));
	expect_rsp(&full, short_req, sizeof(short_req), invalid, sizeof(invalid));
	expect_rsp(&bare, req, sizeof(req), not_sup, sizeof(not_sup));
}

ZTEST(cps_cp, test_request_crank_length)
{
	static const uint8_t req[] = { 0x05 };
	static const uint8_t long_req[] = { 0x05, 0x00 };
	static const uint8_t want[] = { 0x20, 0x05, 0x01, 0x5E, 0x01 }; /* 350 = 175 mm */
	static const uint8_t invalid[] = { 0x20, 0x05, 0x03 };
	static const uint8_t not_sup[] = { 0x20, 0x05, 0x02 };
	struct radiant_ble_cps_cp_decision dec = decide(&full, req, sizeof(req));
	uint8_t buf[RADIANT_BLE_CPS_CP_RSP_MAX];

	zassert_equal(dec.action, RADIANT_BLE_CPS_ACT_REQUEST_CRANK_LENGTH);
	zassert_equal(respond(&full, &dec, 350u, buf), (int)sizeof(want));
	zassert_mem_equal(buf, want, sizeof(want));
	expect_rsp(&full, long_req, sizeof(long_req), invalid, sizeof(invalid));
	expect_rsp(&bare, req, sizeof(req), not_sup, sizeof(not_sup));
}

ZTEST(cps_cp, test_start_offset_compensation)
{
	static const uint8_t req[] = { 0x0C };
	static const uint8_t long_req[] = { 0x0C, 0x01 };
	static const uint8_t ok[] = { 0x20, 0x0C, 0x01, 0xF4, 0xFF }; /* -12 */
	static const uint8_t failed[] = { 0x20, 0x0C, 0x04 };
	static const uint8_t invalid[] = { 0x20, 0x0C, 0x03 };
	static const uint8_t not_sup[] = { 0x20, 0x0C, 0x02 };
	struct radiant_ble_cps_cp_decision dec = decide(&full, req, sizeof(req));
	uint8_t buf[RADIANT_BLE_CPS_CP_RSP_MAX];

	zassert_equal(dec.action, RADIANT_BLE_CPS_ACT_START_OFFSET);
	zassert_equal(respond(&full, &dec, (uint16_t)(int16_t)-12, buf), (int)sizeof(ok));
	zassert_mem_equal(buf, ok, sizeof(ok));
	dec.result = RADIANT_BLE_SC_RESULT_OPERATION_FAILED;
	zassert_equal(respond(&full, &dec, 0x1234u, buf), (int)sizeof(failed),
		      "a failure carries no offset");
	zassert_mem_equal(buf, failed, sizeof(failed));
	expect_rsp(&full, long_req, sizeof(long_req), invalid, sizeof(invalid));
	expect_rsp(&bare, req, sizeof(req), not_sup, sizeof(not_sup));
}

ZTEST(cps_cp, test_other_op_codes_not_supported)
{
	static const uint8_t ops[] = {
		0x00, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0D, 0x0E, 0x0F, 0x10, 0x11,
		0x20, 0x7F, 0xFF,
	};

	for (size_t i = 0; i < sizeof(ops); i++) {
		uint8_t req[3] = { ops[i], 0x00, 0x00 };
		uint8_t want[3] = { 0x20, ops[i], 0x02 };

		/* With and without a parameter: not supported either way. */
		expect_rsp(&full, req, 1u, want, sizeof(want));
		expect_rsp(&full, req, 3u, want, sizeof(want));
		zassert_equal(decide(&full, req, 1u).action, RADIANT_BLE_CPS_ACT_NONE);
	}
}

ZTEST(cps_cp, test_sc_sensor_view)
{
	struct radiant_ble_sc_sensor sc = radiant_ble_cps_sc_sensor(&full);

	zassert_true(sc.cumulative_supported);
	zassert_true(sc.multiple_locations);
	zassert_false(sc.calibration_supported);
	sc = radiant_ble_cps_sc_sensor(&bare);
	zassert_false(sc.cumulative_supported);
	zassert_false(sc.multiple_locations);
}

ZTEST_SUITE(cps_cp, NULL, NULL, NULL, NULL, NULL);
