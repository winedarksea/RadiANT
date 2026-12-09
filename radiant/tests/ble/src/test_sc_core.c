/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The SC Control Point decision function (radiant_ble_sc_cp_decide()) as a
 * decision table over both dialects, plus the response framing, the result
 * mapping and the CPS layering seam (an unknown op comes back for a layer
 * above, and the layer frames its own answer with the shared encoder).
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_sc.h>

static const uint8_t locs[] = {
	RADIANT_BLE_SC_LOC_FRONT_WHEEL, RADIANT_BLE_SC_LOC_LEFT_CRANK,
	RADIANT_BLE_SC_LOC_REAR_WHEEL,
};

/* A CSC sensor with everything; tests clear what they need off. */
static struct radiant_ble_sc_sensor full(void)
{
	return (struct radiant_ble_sc_sensor){
		.cumulative_supported = true,
		.calibration_supported = true,
		.multiple_locations = true,
		.locations = locs,
		.n_locations = ARRAY_SIZE(locs),
	};
}

ZTEST_SUITE(ble_sc_core, NULL, NULL, NULL, NULL, NULL);

ZTEST(ble_sc_core, test_dialect_numbering)
{
	const struct radiant_ble_sc_dialect *sc = &radiant_ble_sc_dialect_sc;
	const struct radiant_ble_sc_dialect *cps = &radiant_ble_sc_dialect_cps;

	zassert_equal(sc->op_set_cumulative, 0x01);
	zassert_equal(sc->op_start_calibration, 0x02);
	zassert_equal(sc->op_update_location, 0x03);
	zassert_equal(sc->op_request_locations, 0x04);
	zassert_equal(sc->op_response, 0x10);
	zassert_equal(sc->att_in_progress, 0x80);
	zassert_equal(sc->att_ccc, 0x81);

	zassert_equal(cps->op_set_cumulative, 0x01);
	zassert_equal(cps->op_start_calibration, 0x00, "CPS calibrates its own way");
	zassert_equal(cps->op_update_location, 0x02);
	zassert_equal(cps->op_request_locations, 0x03);
	zassert_equal(cps->op_response, 0x20);
	zassert_equal(cps->att_in_progress, 0xFE);
	zassert_equal(cps->att_ccc, 0xFD);
}

/* One row of the table: a request against a sensor, in the SC dialect. */
struct row {
	const char *what;
	uint8_t req[6];
	uint8_t len;
	bool cum, cal, multi;
	uint8_t att_err;
	enum radiant_ble_sc_action act;
	uint8_t result;
};

static const struct row rows[] = {
	/* ATT-level refusals come first (see the dedicated case below). */
	{ "set cumulative", { 0x01, 0x78, 0x56, 0x34, 0x12 }, 5, true, true, true,
	  0, RADIANT_BLE_SC_ACT_SET_CUMULATIVE, RADIANT_BLE_SC_RESULT_SUCCESS },
	{ "set cumulative, unsupported", { 0x01, 0, 0, 0, 0 }, 5, false, true, true,
	  0, RADIANT_BLE_SC_ACT_NONE, RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED },
	{ "set cumulative, short", { 0x01, 0, 0, 0 }, 4, true, true, true,
	  0, RADIANT_BLE_SC_ACT_NONE, RADIANT_BLE_SC_RESULT_INVALID_PARAM },
	{ "set cumulative, long", { 0x01, 0, 0, 0, 0, 0 }, 6, true, true, true,
	  0, RADIANT_BLE_SC_ACT_NONE, RADIANT_BLE_SC_RESULT_INVALID_PARAM },
	{ "set cumulative, unsupported and short", { 0x01 }, 1, false, true, true,
	  0, RADIANT_BLE_SC_ACT_NONE, RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED },
	{ "calibrate", { 0x02 }, 1, true, true, true,
	  0, RADIANT_BLE_SC_ACT_START_CALIBRATION, RADIANT_BLE_SC_RESULT_SUCCESS },
	{ "calibrate, unsupported", { 0x02 }, 1, true, false, true,
	  0, RADIANT_BLE_SC_ACT_NONE, RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED },
	{ "calibrate, with a parameter", { 0x02, 0x00 }, 2, true, true, true,
	  0, RADIANT_BLE_SC_ACT_NONE, RADIANT_BLE_SC_RESULT_INVALID_PARAM },
	{ "update location", { 0x03, RADIANT_BLE_SC_LOC_LEFT_CRANK }, 2, true, true, true,
	  0, RADIANT_BLE_SC_ACT_SET_LOCATION, RADIANT_BLE_SC_RESULT_SUCCESS },
	{ "update location, not in the list", { 0x03, RADIANT_BLE_SC_LOC_CHEST }, 2,
	  true, true, true, 0, RADIANT_BLE_SC_ACT_NONE, RADIANT_BLE_SC_RESULT_INVALID_PARAM },
	{ "update location, reserved value", { 0x03, 0x11 }, 2, true, true, true,
	  0, RADIANT_BLE_SC_ACT_NONE, RADIANT_BLE_SC_RESULT_INVALID_PARAM },
	{ "update location, no parameter", { 0x03 }, 1, true, true, true,
	  0, RADIANT_BLE_SC_ACT_NONE, RADIANT_BLE_SC_RESULT_INVALID_PARAM },
	{ "update location, single-location sensor", { 0x03, 4 }, 2, true, true, false,
	  0, RADIANT_BLE_SC_ACT_NONE, RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED },
	{ "request locations", { 0x04 }, 1, true, true, true,
	  0, RADIANT_BLE_SC_ACT_NONE, RADIANT_BLE_SC_RESULT_SUCCESS },
	{ "request locations, single-location sensor", { 0x04 }, 1, true, true, false,
	  0, RADIANT_BLE_SC_ACT_NONE, RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED },
	{ "request locations, with a parameter", { 0x04, 0 }, 2, true, true, true,
	  0, RADIANT_BLE_SC_ACT_NONE, RADIANT_BLE_SC_RESULT_INVALID_PARAM },
	{ "reserved op 0x00", { 0x00 }, 1, true, true, true,
	  0, RADIANT_BLE_SC_ACT_UNKNOWN_OP, RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED },
	{ "response code op written", { 0x10 }, 1, true, true, true,
	  0, RADIANT_BLE_SC_ACT_UNKNOWN_OP, RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED },
	{ "unknown op", { 0x7F, 1, 2 }, 3, true, true, true,
	  0, RADIANT_BLE_SC_ACT_UNKNOWN_OP, RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED },
};

ZTEST(ble_sc_core, test_decision_table_sc)
{
	for (size_t i = 0; i < ARRAY_SIZE(rows); i++) {
		const struct row *r = &rows[i];
		struct radiant_ble_sc_sensor s = full();
		struct radiant_ble_sc_cp_decision d;

		s.cumulative_supported = r->cum;
		s.calibration_supported = r->cal;
		s.multiple_locations = r->multi;
		d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_sc, &s, r->req, r->len,
					     true, false);
		zassert_equal(d.att_err, r->att_err, "%s: att", r->what);
		zassert_equal(d.action, r->act, "%s: action %d", r->what, d.action);
		zassert_equal(d.result, r->result, "%s: result %u", r->what, d.result);
		zassert_equal(d.request_op, r->req[0], "%s: op", r->what);
	}
}

ZTEST(ble_sc_core, test_cumulative_and_location_values)
{
	static const uint8_t set[] = { 0x01, 0x78, 0x56, 0x34, 0x12 };
	static const uint8_t loc[] = { 0x03, RADIANT_BLE_SC_LOC_REAR_WHEEL };
	struct radiant_ble_sc_sensor s = full();
	struct radiant_ble_sc_cp_decision d;

	d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_sc, &s, set, sizeof(set), true,
				     false);
	zassert_equal(d.cumulative, 0x12345678u, "UINT32 little-endian");
	d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_sc, &s, loc, sizeof(loc), true,
				     false);
	zassert_equal(d.location, RADIANT_BLE_SC_LOC_REAR_WHEEL);
}

ZTEST(ble_sc_core, test_att_refusals_in_order)
{
	static const uint8_t req[] = { 0x04 };
	struct radiant_ble_sc_sensor s = full();
	struct radiant_ble_sc_cp_decision d;

	/* Empty write first, whatever else is wrong. */
	d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_sc, &s, req, 0, false, true);
	zassert_equal(d.att_err, RADIANT_BLE_ATT_INVALID_ATT_LEN);
	/* Then a procedure in progress, before the CCC. */
	d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_sc, &s, req, 1, false, true);
	zassert_equal(d.att_err, 0x80);
	d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_cps, &s, req, 1, false, true);
	zassert_equal(d.att_err, 0xFE);
	/* Then indications off. */
	d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_sc, &s, req, 1, false, false);
	zassert_equal(d.att_err, 0x81);
	d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_cps, &s, req, 1, false, false);
	zassert_equal(d.att_err, 0xFD);
	zassert_equal(d.action, RADIANT_BLE_SC_ACT_NONE, "a refused write does nothing");
	/* NULLs are an empty write. */
	d = radiant_ble_sc_cp_decide(NULL, &s, req, 1, true, false);
	zassert_equal(d.att_err, RADIANT_BLE_ATT_INVALID_ATT_LEN);
	d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_sc, NULL, req, 1, true, false);
	zassert_equal(d.att_err, RADIANT_BLE_ATT_INVALID_ATT_LEN);
	d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_sc, &s, NULL, 1, true, false);
	zassert_equal(d.att_err, RADIANT_BLE_ATT_INVALID_ATT_LEN);
}

ZTEST(ble_sc_core, test_cps_dialect)
{
	struct radiant_ble_sc_sensor s = full();
	struct radiant_ble_sc_cp_decision d;
	static const uint8_t upd[] = { 0x02, RADIANT_BLE_SC_LOC_LEFT_CRANK };
	static const uint8_t req[] = { 0x03 };
	static const uint8_t crank[] = { 0x04, 0x5E, 0x01 }; /* Set Crank Length 175.0 mm */
	static const uint8_t offset[] = { 0x0C };            /* Start Offset Compensation */

	d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_cps, &s, upd, sizeof(upd), true,
				     false);
	zassert_equal(d.action, RADIANT_BLE_SC_ACT_SET_LOCATION, "CPS 0x02 is Update Location");
	d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_cps, &s, req, sizeof(req), true,
				     false);
	zassert_equal(d.result, RADIANT_BLE_SC_RESULT_SUCCESS, "CPS 0x03 is Request Locations");
	zassert_equal(d.action, RADIANT_BLE_SC_ACT_NONE);

	/* CPS's own ops come back for the layer above. In the SC dialect 0x04
	 * is Request Locations; in CPS it is Set Crank Length. */
	d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_cps, &s, crank, sizeof(crank), true,
				     false);
	zassert_equal(d.action, RADIANT_BLE_SC_ACT_UNKNOWN_OP);
	zassert_equal(d.request_op, 0x04);
	d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_cps, &s, offset, sizeof(offset),
				     true, false);
	zassert_equal(d.action, RADIANT_BLE_SC_ACT_UNKNOWN_OP);
	/* No calibration op in CPS: 0x02 is never Start Calibration there. */
	zassert_not_equal(d.action, RADIANT_BLE_SC_ACT_START_CALIBRATION);
}

ZTEST(ble_sc_core, test_cps_layer_frames_its_own_answer)
{
	uint8_t buf[8];
	static const uint8_t crank_rsp_param[] = { 0x5E, 0x01 };

	/* A layer answering CPS Request Crank Length (0x05) with 175.0 mm. */
	zassert_equal(radiant_ble_sc_cp_response(&radiant_ble_sc_dialect_cps, 0x05,
						 RADIANT_BLE_SC_RESULT_SUCCESS, crank_rsp_param,
						 sizeof(crank_rsp_param), buf, sizeof(buf)),
		      5);
	zassert_equal(buf[0], 0x20);
	zassert_equal(buf[1], 0x05);
	zassert_equal(buf[2], 0x01);
	zassert_equal(buf[3], 0x5E);
	zassert_equal(buf[4], 0x01);
}

ZTEST(ble_sc_core, test_responses)
{
	struct radiant_ble_sc_sensor s = full();
	struct radiant_ble_sc_cp_decision d;
	static const uint8_t req[] = { 0x04 };
	static const uint8_t set[] = { 0x01, 1, 0, 0, 0 };
	uint8_t buf[3 + RADIANT_BLE_SC_LOCATIONS_MAX];
	int n;

	/* Request Supported Sensor Locations: the list follows. */
	d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_sc, &s, req, sizeof(req), true,
				     false);
	n = radiant_ble_sc_cp_respond(&radiant_ble_sc_dialect_sc, &s, &d, buf, sizeof(buf));
	zassert_equal(n, 3 + ARRAY_SIZE(locs));
	zassert_equal(buf[0], 0x10);
	zassert_equal(buf[1], 0x04);
	zassert_equal(buf[2], 0x01);
	zassert_mem_equal(&buf[3], locs, sizeof(locs));

	/* Refused: no list. */
	s.multiple_locations = false;
	d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_sc, &s, req, sizeof(req), true,
				     false);
	n = radiant_ble_sc_cp_respond(&radiant_ble_sc_dialect_sc, &s, &d, buf, sizeof(buf));
	zassert_equal(n, 3);
	zassert_equal(buf[2], RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED);

	/* An action that failed: the caller's result is what goes out. */
	s = full();
	d = radiant_ble_sc_cp_decide(&radiant_ble_sc_dialect_sc, &s, set, sizeof(set), true,
				     false);
	d.result = radiant_ble_sc_result_for(-EIO);
	n = radiant_ble_sc_cp_respond(&radiant_ble_sc_dialect_sc, &s, &d, buf, sizeof(buf));
	zassert_equal(n, 3);
	zassert_equal(buf[1], 0x01);
	zassert_equal(buf[2], RADIANT_BLE_SC_RESULT_OPERATION_FAILED);

	/* Too small a buffer; an ATT refusal has no response. */
	zassert_equal(radiant_ble_sc_cp_respond(&radiant_ble_sc_dialect_sc, &s, &d, buf, 2),
		      -ENOMEM);
	d.att_err = 0x81;
	zassert_equal(radiant_ble_sc_cp_respond(&radiant_ble_sc_dialect_sc, &s, &d, buf,
						sizeof(buf)),
		      -EINVAL);
	zassert_equal(radiant_ble_sc_cp_response(&radiant_ble_sc_dialect_sc, 1, 1, NULL, 1, buf,
						 sizeof(buf)),
		      -EINVAL);
}

ZTEST(ble_sc_core, test_result_for_and_location_supported)
{
	struct radiant_ble_sc_sensor s = full();

	zassert_equal(radiant_ble_sc_result_for(0), RADIANT_BLE_SC_RESULT_SUCCESS);
	zassert_equal(radiant_ble_sc_result_for(-ENOTSUP), RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED);
	zassert_equal(radiant_ble_sc_result_for(-EINVAL), RADIANT_BLE_SC_RESULT_INVALID_PARAM);
	zassert_equal(radiant_ble_sc_result_for(-ERANGE), RADIANT_BLE_SC_RESULT_INVALID_PARAM);
	zassert_equal(radiant_ble_sc_result_for(-EIO), RADIANT_BLE_SC_RESULT_OPERATION_FAILED);

	zassert_true(radiant_ble_sc_location_supported(&s, RADIANT_BLE_SC_LOC_REAR_WHEEL));
	zassert_false(radiant_ble_sc_location_supported(&s, RADIANT_BLE_SC_LOC_OTHER));
	zassert_false(radiant_ble_sc_location_supported(NULL, 4));
	s.locations = NULL;
	zassert_false(radiant_ble_sc_location_supported(&s, 4));
}
