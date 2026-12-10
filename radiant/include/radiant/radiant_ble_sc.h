/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_sc.h - the Sensor Location characteristic (0x2A5D) and the SC
 * Control Point (0x2A55) decision function shared by the SIG Cycling Speed
 * and Cadence (CSCS 1.0) and Running Speed and Cadence (RSCS 1.0) services,
 * with the common procedures the Cycling Power Control Point (0x2A66, CPS 1.1)
 * also has (CONFIG_RADIANT_BLE_SC).
 *
 * WHAT IS SHARED. Three procedures with the same meaning in all three
 * services, and the same response framing ([Response Code op, request op,
 * result, parameters...] indicated back):
 *
 *   - Set Cumulative Value (UINT32): CSCS the wheel revolutions, RSCS the
 *     total distance (1/10 m), CPS the wheel revolutions;
 *   - Update Sensor Location (UINT8, one of the sensor's supported ones);
 *   - Request Supported Sensor Locations (answered with the list);
 *   - and RSCS's Start Sensor Calibration (no parameter).
 *
 * WHAT DIFFERS is the numbering, so it is data: a dialect. The SC Control
 * Point numbers them 0x01 / 0x03 / 0x04 (and 0x02 calibration) with Response
 * Code 0x10; CPS numbers them 0x01 / 0x02 / 0x03 with Response Code 0x20.
 * The ATT errors differ as well: CSCS/RSCS define 0x80 Procedure Already In
 * Progress and 0x81 Client Characteristic Configuration Descriptor Improperly
 * Configured; CPS uses the Core Specification Supplement's common 0xFE and
 * 0xFD.
 *
 * HOW A CPS LAYER WOULD SIT ON TOP (not written yet: Phase 2).
 * radiant_ble_sc_cp_decide() runs the ATT checks and the common procedures
 * with the CPS dialect; an op code it does not know comes back as
 * RADIANT_BLE_SC_ACT_UNKNOWN_OP with result Op Code Not Supported. A CPS
 * layer can then decide its own op codes (Set Crank Length 0x04, Start
 * Offset Compensation 0x0C, ...) from the same request and frame its answer
 * with radiant_ble_sc_cp_response() - or answer the UNKNOWN_OP result as it
 * is. Today only the dialect table (op codes, response code, ATT errors)
 * exists; no CPS-specific op code is decided here.
 *
 * THE PATTERN is radiant_ble_ftms_core.c's: a pure decision (no kernel, no
 * Bluetooth host, radiant/tests/ble runs the decision table on native_sim),
 * an action the GATT glue performs (store the value, persist it with
 * radiant_sensor_settings, start the calibration), radiant_ble_sc_result_for()
 * turning the action's return code into a result, and the response bytes from
 * radiant_ble_sc_cp_respond().
 */
#ifndef RADIANT_BLE_SC_H_
#define RADIANT_BLE_SC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Sensor Location (0x2A5D), GATT Specification Supplement ────────────── */
#define RADIANT_BLE_SC_LOC_OTHER        0u
#define RADIANT_BLE_SC_LOC_TOP_OF_SHOE  1u
#define RADIANT_BLE_SC_LOC_IN_SHOE      2u
#define RADIANT_BLE_SC_LOC_HIP          3u
#define RADIANT_BLE_SC_LOC_FRONT_WHEEL  4u
#define RADIANT_BLE_SC_LOC_LEFT_CRANK   5u
#define RADIANT_BLE_SC_LOC_RIGHT_CRANK  6u
#define RADIANT_BLE_SC_LOC_LEFT_PEDAL   7u
#define RADIANT_BLE_SC_LOC_RIGHT_PEDAL  8u
#define RADIANT_BLE_SC_LOC_FRONT_HUB    9u
#define RADIANT_BLE_SC_LOC_REAR_DROPOUT 10u
#define RADIANT_BLE_SC_LOC_CHAINSTAY    11u
#define RADIANT_BLE_SC_LOC_REAR_WHEEL   12u
#define RADIANT_BLE_SC_LOC_REAR_HUB     13u
#define RADIANT_BLE_SC_LOC_CHEST        14u
#define RADIANT_BLE_SC_LOC_SPIDER       15u
#define RADIANT_BLE_SC_LOC_CHAIN_RING   16u
#define RADIANT_BLE_SC_LOC_MAX          16u /* 17..255 reserved */

/* At most this many supported locations (the whole defined set). */
#define RADIANT_BLE_SC_LOCATIONS_MAX (RADIANT_BLE_SC_LOC_MAX + 1u)

/* ── Op codes ───────────────────────────────────────────────────────────── */
/* SC Control Point (CSCS 1.0 / RSCS 1.0). */
#define RADIANT_BLE_SC_OP_SET_CUMULATIVE    0x01u
#define RADIANT_BLE_SC_OP_START_CALIBRATION 0x02u /* RSCS only */
#define RADIANT_BLE_SC_OP_UPDATE_LOCATION   0x03u
#define RADIANT_BLE_SC_OP_REQUEST_LOCATIONS 0x04u
#define RADIANT_BLE_SC_OP_RESPONSE          0x10u
/* The same procedures in the Cycling Power Control Point (CPS 1.1). */
#define RADIANT_BLE_CPS_OP_SET_CUMULATIVE    0x01u
#define RADIANT_BLE_CPS_OP_UPDATE_LOCATION   0x02u
#define RADIANT_BLE_CPS_OP_REQUEST_LOCATIONS 0x03u
#define RADIANT_BLE_CPS_OP_RESPONSE          0x20u

/* ── Response values (common to both control points) ─────────────────────── */
#define RADIANT_BLE_SC_RESULT_SUCCESS          0x01u
#define RADIANT_BLE_SC_RESULT_OP_NOT_SUPPORTED 0x02u
#define RADIANT_BLE_SC_RESULT_INVALID_PARAM    0x03u
#define RADIANT_BLE_SC_RESULT_OPERATION_FAILED 0x04u

/* ── ATT errors a control-point write is refused with ───────────────────── */
#define RADIANT_BLE_SC_ATT_IN_PROGRESS  0x80u /* CSCS/RSCS */
#define RADIANT_BLE_SC_ATT_CCC          0x81u /* CSCS/RSCS */
#define RADIANT_BLE_ATT_IN_PROGRESS     0xFEu /* Core Spec Supplement (CPS) */
#define RADIANT_BLE_ATT_CCC_IMPROPER    0xFDu /* Core Spec Supplement (CPS) */
#define RADIANT_BLE_ATT_INVALID_ATT_LEN 0x0Du /* an empty write */

/* A control point's numbering of the common procedures. An op of 0 is
 * absent in that dialect (0x00 is reserved in both control points). */
struct radiant_ble_sc_dialect {
	uint8_t op_set_cumulative;
	uint8_t op_start_calibration;
	uint8_t op_update_location;
	uint8_t op_request_locations;
	uint8_t op_response;
	uint8_t att_in_progress;
	uint8_t att_ccc;
};

/* CSCS and RSCS (SC Control Point 0x2A55). */
extern const struct radiant_ble_sc_dialect radiant_ble_sc_dialect_sc;
/* CPS (Cycling Power Control Point 0x2A66): no calibration op here - CPS's
 * own Start Offset Compensation is a layer above. */
extern const struct radiant_ble_sc_dialect radiant_ble_sc_dialect_cps;

/* What the sensor supports - its Feature characteristic's view. */
struct radiant_ble_sc_sensor {
	/* CSCS Wheel Revolution Data / RSCS Total Distance / CPS Wheel
	 * Revolution Data supported: Set Cumulative Value is available. */
	bool cumulative_supported;
	/* RSCS Sensor Calibration Procedure supported. */
	bool calibration_supported;
	/* Multiple Sensor Locations supported: Update Sensor Location and
	 * Request Supported Sensor Locations are available. */
	bool multiple_locations;
	/* The supported locations (each 0..RADIANT_BLE_SC_LOC_MAX). */
	const uint8_t *locations;
	uint8_t n_locations;
};

enum radiant_ble_sc_action {
	RADIANT_BLE_SC_ACT_NONE = 0,          /* answer `result`; nothing to do */
	RADIANT_BLE_SC_ACT_SET_CUMULATIVE,    /* store `cumulative`, then answer */
	RADIANT_BLE_SC_ACT_START_CALIBRATION, /* start it, then answer */
	RADIANT_BLE_SC_ACT_SET_LOCATION,      /* store `location`, then answer */
	RADIANT_BLE_SC_ACT_UNKNOWN_OP,        /* not a common op: a layer above
					       * may decide it; else answer
					       * `result` (Op Code Not Supported) */
};

struct radiant_ble_sc_cp_decision {
	/* Non-zero: refuse the write with this ATT error. Nothing else
	 * happens and no response is indicated. */
	uint8_t att_err;
	enum radiant_ble_sc_action action;
	uint8_t request_op;
	/* The result to answer: SUCCESS for an action (the caller replaces it
	 * with radiant_ble_sc_result_for() of the action's return code). */
	uint8_t result;
	uint32_t cumulative; /* SET_CUMULATIVE */
	uint8_t location;    /* SET_LOCATION */
};

/*
 * THE DECISION. Pure. In order:
 *   1. an empty write: att_err RADIANT_BLE_ATT_INVALID_ATT_LEN;
 *   2. a procedure in progress (the previous response not yet confirmed):
 *      att_err d->att_in_progress;
 *   3. indications not enabled on the control point: att_err d->att_ccc;
 *   4. the op code: an op the dialect has but the sensor does not support
 *      (no cumulative value, no calibration, a single location) is Op Code
 *      Not Supported; a supported op with a parameter of the wrong length is
 *      Invalid Parameter, as is Update Sensor Location to a location not in
 *      the supported list; an op the dialect does not have is UNKNOWN_OP.
 */
struct radiant_ble_sc_cp_decision
radiant_ble_sc_cp_decide(const struct radiant_ble_sc_dialect *d,
			 const struct radiant_ble_sc_sensor *s, const uint8_t *data,
			 size_t len, bool indications_enabled, bool in_progress);

/* Whether `loc` is one of the sensor's supported locations. */
bool radiant_ble_sc_location_supported(const struct radiant_ble_sc_sensor *s, uint8_t loc);

/* An action's return code as a result: 0 SUCCESS, -ENOTSUP OP_NOT_SUPPORTED,
 * -EINVAL / -ERANGE INVALID_PARAM, anything else OPERATION_FAILED. */
uint8_t radiant_ble_sc_result_for(int rc);

/*
 * Response Code bytes: [d->op_response, request_op, result, params...].
 * Returns the length, -EINVAL for NULLs (params may be NULL with n 0), or
 * -ENOMEM when cap is too small.
 */
int radiant_ble_sc_cp_response(const struct radiant_ble_sc_dialect *d, uint8_t request_op,
			       uint8_t result, const uint8_t *params, size_t n,
			       uint8_t *buf, size_t cap);

/*
 * The response to a decision (after the caller ran its action and set its
 * result): the location list follows a successful Request Supported Sensor
 * Locations, nothing follows anything else. -EINVAL for a decision that
 * carries an ATT error (it has no response).
 */
int radiant_ble_sc_cp_respond(const struct radiant_ble_sc_dialect *d,
			      const struct radiant_ble_sc_sensor *s,
			      const struct radiant_ble_sc_cp_decision *dec, uint8_t *buf,
			      size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_BLE_SC_H_ */
