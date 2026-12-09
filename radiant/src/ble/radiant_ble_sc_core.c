/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_sc_core.c - the SC Control Point decision function and its
 * response framing, pure: no kernel, no Bluetooth host. Compiled into an
 * image by CONFIG_RADIANT_BLE_SC and, unmodified, by radiant/tests/ble on
 * native_sim. See <radiant/radiant_ble_sc.h>.
 */

#include <errno.h>
#include <string.h>

#include <radiant/radiant_ble_sc.h>

const struct radiant_ble_sc_dialect radiant_ble_sc_dialect_sc = {
	.op_set_cumulative = RADIANT_BLE_SC_OP_SET_CUMULATIVE,
	.op_start_calibration = RADIANT_BLE_SC_OP_START_CALIBRATION,
	.op_update_location = RADIANT_BLE_SC_OP_UPDATE_LOCATION,
	.op_request_locations = RADIANT_BLE_SC_OP_REQUEST_LOCATIONS,
	.op_response = RADIANT_BLE_SC_OP_RESPONSE,
	.att_in_progress = RADIANT_BLE_SC_ATT_IN_PROGRESS,
	.att_ccc = RADIANT_BLE_SC_ATT_CCC,
};

const struct radiant_ble_sc_dialect radiant_ble_sc_dialect_cps = {
	.op_set_cumulative = RADIANT_BLE_CPS_OP_SET_CUMULATIVE,
	.op_start_calibration = 0u,
	.op_update_location = RADIANT_BLE_CPS_OP_UPDATE_LOCATION,
	.op_request_locations = RADIANT_BLE_CPS_OP_REQUEST_LOCATIONS,
	.op_response = RADIANT_BLE_CPS_OP_RESPONSE,
	.att_in_progress = RADIANT_BLE_ATT_IN_PROGRESS,
	.att_ccc = RADIANT_BLE_ATT_CCC_IMPROPER,
};

bool radiant_ble_sc_location_supported(const struct radiant_ble_sc_sensor *s, uint8_t loc)
{
	if (s == NULL || s->locations == NULL || loc > RADIANT_BLE_SC_LOC_MAX) {
		return false;
	}
	for (uint8_t i = 0u; i < s->n_locations; i++) {
		if (s->locations[i] == loc) {
			return true;
		}
	}
	return false;
}

uint8_t radiant_ble_sc_result_for(int rc)
{
	switch (rc) {
	case 0:
		return RADIANT_BLE_SC_RESULT_SUCCESS;
	case -ENOTSUP:
		return RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED;
	case -EINVAL:
	case -ERANGE:
		return RADIANT_BLE_SC_RESULT_INVALID_PARAM;
	default:
		return RADIANT_BLE_SC_RESULT_OPERATION_FAILED;
	}
}

static bool is_op(uint8_t dialect_op, uint8_t op)
{
	return dialect_op != 0u && dialect_op == op;
}

struct radiant_ble_sc_cp_decision
radiant_ble_sc_cp_decide(const struct radiant_ble_sc_dialect *d,
			 const struct radiant_ble_sc_sensor *s, const uint8_t *data,
			 size_t len, bool indications_enabled, bool in_progress)
{
	struct radiant_ble_sc_cp_decision dec;
	uint8_t op;

	memset(&dec, 0, sizeof(dec));
	if (d == NULL || s == NULL || data == NULL || len == 0u) {
		dec.att_err = RADIANT_BLE_ATT_INVALID_ATT_LEN;
		return dec;
	}
	if (in_progress) {
		dec.att_err = d->att_in_progress;
		return dec;
	}
	if (!indications_enabled) {
		dec.att_err = d->att_ccc;
		return dec;
	}

	op = data[0];
	dec.request_op = op;
	dec.result = RADIANT_BLE_SC_RESULT_SUCCESS;

	if (is_op(d->op_set_cumulative, op)) {
		if (!s->cumulative_supported) {
			dec.result = RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED;
		} else if (len != 5u) {
			dec.result = RADIANT_BLE_SC_RESULT_INVALID_PARAM;
		} else {
			dec.action = RADIANT_BLE_SC_ACT_SET_CUMULATIVE;
			dec.cumulative = (uint32_t)data[1] | ((uint32_t)data[2] << 8) |
					 ((uint32_t)data[3] << 16) | ((uint32_t)data[4] << 24);
		}
	} else if (is_op(d->op_start_calibration, op)) {
		if (!s->calibration_supported) {
			dec.result = RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED;
		} else if (len != 1u) {
			dec.result = RADIANT_BLE_SC_RESULT_INVALID_PARAM;
		} else {
			dec.action = RADIANT_BLE_SC_ACT_START_CALIBRATION;
		}
	} else if (is_op(d->op_update_location, op)) {
		if (!s->multiple_locations) {
			dec.result = RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED;
		} else if (len != 2u || !radiant_ble_sc_location_supported(s, data[1])) {
			dec.result = RADIANT_BLE_SC_RESULT_INVALID_PARAM;
		} else {
			dec.action = RADIANT_BLE_SC_ACT_SET_LOCATION;
			dec.location = data[1];
		}
	} else if (is_op(d->op_request_locations, op)) {
		if (!s->multiple_locations) {
			dec.result = RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED;
		} else if (len != 1u) {
			dec.result = RADIANT_BLE_SC_RESULT_INVALID_PARAM;
		}
		/* else SUCCESS, ACT_NONE: the response carries the list. */
	} else {
		dec.action = RADIANT_BLE_SC_ACT_UNKNOWN_OP;
		dec.result = RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED;
	}
	return dec;
}

int radiant_ble_sc_cp_response(const struct radiant_ble_sc_dialect *d, uint8_t request_op,
			       uint8_t result, const uint8_t *params, size_t n,
			       uint8_t *buf, size_t cap)
{
	if (d == NULL || buf == NULL || (params == NULL && n > 0u)) {
		return -EINVAL;
	}
	if (cap < 3u + n) {
		return -ENOMEM;
	}
	buf[0] = d->op_response;
	buf[1] = request_op;
	buf[2] = result;
	if (n > 0u) {
		memcpy(&buf[3], params, n);
	}
	return (int)(3u + n);
}

int radiant_ble_sc_cp_respond(const struct radiant_ble_sc_dialect *d,
			      const struct radiant_ble_sc_sensor *s,
			      const struct radiant_ble_sc_cp_decision *dec, uint8_t *buf,
			      size_t cap)
{
	const uint8_t *params = NULL;
	size_t n = 0u;

	if (d == NULL || s == NULL || dec == NULL || dec->att_err != 0u) {
		return -EINVAL;
	}
	if (is_op(d->op_request_locations, dec->request_op) &&
	    dec->result == RADIANT_BLE_SC_RESULT_SUCCESS) {
		params = s->locations;
		n = (s->locations != NULL) ? s->n_locations : 0u;
	}
	return radiant_ble_sc_cp_response(d, dec->request_op, dec->result, params, n, buf, cap);
}
