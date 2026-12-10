/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_cps.h - the Bluetooth SIG Cycling Power Service (CPS 1.1), for a
 * power meter that also broadcasts ANT+ Bicycle Power 0x0B
 * (CONFIG_RADIANT_BLE_CPS). Neither Zephyr nor NCS ships a CPS.
 *
 * FOUR CHARACTERISTICS, the ones CPS 1.1 makes mandatory for what this
 * service supports:
 *
 *   - Cycling Power Measurement 0x2A63: notify. The bytes come from the pure
 *     encoder radiant_ble_cps_encode(): flags, Instantaneous Power, and the
 *     optional Pedal Power Balance, Accumulated Torque, Wheel Revolution Data
 *     (UINT32 revolutions + UINT16 event time in 1/2048 s), Crank Revolution
 *     Data (UINT16 revolutions + UINT16 event time in 1/1024 s) and
 *     Accumulated Energy (UINT16 kJ). The extreme magnitudes, angles and dead
 *     spot angles are never sent (their Feature bits stay clear), so every
 *     measurement fits the 20-byte payload of the default ATT MTU (19 bytes
 *     at most).
 *   - Cycling Power Feature 0x2A65: read, the 32-bit feature word.
 *   - Sensor Location 0x2A5D: read (the shared radiant_ble_sc.h values).
 *   - Cycling Power Control Point 0x2A66: write + indicate, decided by
 *     radiant_ble_cps_cp_decide() on top of radiant_ble_sc's CPS dialect.
 *
 * THE CONTROL POINT. The common procedures come from radiant_ble_sc_cp_decide()
 * with radiant_ble_sc_dialect_cps (Set Cumulative Value 0x01, Update Sensor
 * Location 0x02, Request Supported Sensor Locations 0x03; Response Code 0x20;
 * ATT errors 0xFE Procedure Already In Progress and 0xFD Client
 * Characteristic Configuration Descriptor Improperly Configured - the common
 * profile and service error codes of the Core Specification Supplement,
 * Part B, which CPS 1.1 refers to [recalled, unverified: no copy of either
 * document here]). This layer
 * adds the CPS-only op codes:
 *
 *   0x04 Set Crank Length      UINT16, 1/2 mm. Needs Crank Length Adjustment
 *                              Supported (feature bit 12). A length outside
 *                              110.0 .. 236.5 mm is Invalid Parameter (the
 *                              range of ANT+ Bicycle Power Device Profile
 *                              Rev 5.1 section 15.2.1, Crank Parameters
 *                              subpage 0x01: 0.5 mm steps, 110 to 236.5 mm;
 *                              CPS 1.1 states no range [recalled]).
 *   0x05 Request Crank Length  answered with the UINT16 length. Bit 12.
 *   0x0C Start Offset          needs Offset Compensation Supported (bit 9).
 *        Compensation          ASYNCHRONOUS: the write is accepted, the
 *                              procedure stays in progress (further writes
 *                              get 0xFE) until the driver's result is
 *                              indicated: Success with the SINT16 raw offset,
 *                              or Operation Failed (the SINT16 response
 *                              parameter is CPS 1.1's Control Point
 *                              procedure, not the GSS [recalled,
 *                              unverified]).
 *
 * and answers every other op code - Set/Request Chain Length 0x06/0x07,
 * Chain Weight 0x08/0x09, Span Length 0x0A/0x0B, Mask Measurement Content
 * 0x0D, Request Sampling Rate 0x0E, Request Factory Calibration Date 0x0F,
 * Start Enhanced Offset Compensation 0x10 and anything reserved - with Op
 * Code Not Supported: none of their Feature bits is ever set here. A CPS-only
 * op whose Feature bit the sensor clears is Op Code Not Supported too, and a
 * supported op with a parameter of the wrong length is Invalid Parameter.
 *
 * Open permissions, as CPS 1.1 requires none: a collector reads a power
 * meter without pairing (Zwift, a phone, a head unit).
 *
 * THE PATTERN is radiant_ble_hrs's: a pure core (radiant_ble_cps_core.c, no
 * kernel, no Bluetooth host; radiant/tests/cps runs it on native_sim) under a
 * thin GATT file (radiant_ble_cps.c). The service's actions reach the
 * application through struct radiant_ble_cps_ops; radiant_sensor_power.h is
 * the publisher that fills the measurement and owns the calibration seam.
 *
 * SIG qualification of this service implementation remains the
 * manufacturer's job, as for HRS and FTMS.
 */
#ifndef RADIANT_BLE_CPS_H_
#define RADIANT_BLE_CPS_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_ble_sc.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Cycling Power Measurement flags (CPS 1.1, UINT16) ──────────────────── */
#define RADIANT_BLE_CPS_MF_BALANCE          0x0001u /* bit 0 */
#define RADIANT_BLE_CPS_MF_BALANCE_LEFT     0x0002u /* bit 1: reference is left */
#define RADIANT_BLE_CPS_MF_TORQUE           0x0004u /* bit 2 */
#define RADIANT_BLE_CPS_MF_TORQUE_CRANK     0x0008u /* bit 3: crank based */
#define RADIANT_BLE_CPS_MF_WHEEL            0x0010u /* bit 4 */
#define RADIANT_BLE_CPS_MF_CRANK            0x0020u /* bit 5 */
#define RADIANT_BLE_CPS_MF_EXTREME_FORCE    0x0040u /* bit 6: never set here */
#define RADIANT_BLE_CPS_MF_EXTREME_TORQUE   0x0080u /* bit 7: never set here */
#define RADIANT_BLE_CPS_MF_EXTREME_ANGLES   0x0100u /* bit 8: never set here */
#define RADIANT_BLE_CPS_MF_TDS              0x0200u /* bit 9: never set here */
#define RADIANT_BLE_CPS_MF_BDS              0x0400u /* bit 10: never set here */
#define RADIANT_BLE_CPS_MF_ENERGY           0x0800u /* bit 11 */
#define RADIANT_BLE_CPS_MF_OFFSET_IND       0x1000u /* bit 12 */

/* ── Cycling Power Feature bits (CPS 1.1, UINT32) ───────────────────────── */
#define RADIANT_BLE_CPS_F_BALANCE           (1u << 0)
#define RADIANT_BLE_CPS_F_TORQUE            (1u << 1)
#define RADIANT_BLE_CPS_F_WHEEL             (1u << 2)
#define RADIANT_BLE_CPS_F_CRANK             (1u << 3)
#define RADIANT_BLE_CPS_F_EXTREME_MAG       (1u << 4)
#define RADIANT_BLE_CPS_F_EXTREME_ANGLES    (1u << 5)
#define RADIANT_BLE_CPS_F_DEAD_SPOTS        (1u << 6)
#define RADIANT_BLE_CPS_F_ENERGY            (1u << 7)
#define RADIANT_BLE_CPS_F_OFFSET_IND        (1u << 8)
#define RADIANT_BLE_CPS_F_OFFSET_COMP       (1u << 9)
#define RADIANT_BLE_CPS_F_MASKING           (1u << 10)
#define RADIANT_BLE_CPS_F_MULTI_LOCATION    (1u << 11)
#define RADIANT_BLE_CPS_F_CRANK_LENGTH      (1u << 12)
#define RADIANT_BLE_CPS_F_CHAIN_LENGTH      (1u << 13)
#define RADIANT_BLE_CPS_F_CHAIN_WEIGHT      (1u << 14)
#define RADIANT_BLE_CPS_F_SPAN_LENGTH       (1u << 15)
#define RADIANT_BLE_CPS_F_CONTEXT_TORQUE    (1u << 16) /* 0 force, 1 torque based */
#define RADIANT_BLE_CPS_F_DIRECTION         (1u << 17)
#define RADIANT_BLE_CPS_F_FACTORY_CAL_DATE  (1u << 18)
#define RADIANT_BLE_CPS_F_ENHANCED_OFFSET   (1u << 19)
/* Bits 20-21, Distributed System Support: 00 unspecified (legacy sensor),
 * 01 not for use in a distributed system, 10 for use in one. */
#define RADIANT_BLE_CPS_F_DIST_NOT_FOR_USE  (1u << 20)
#define RADIANT_BLE_CPS_F_DIST_FOR_USE      (2u << 20)

/* The feature bits this implementation can honour. Any other bit promises a
 * field or a procedure that is not here; radiant_ble_cps_features_valid()
 * refuses it. */
#define RADIANT_BLE_CPS_F_IMPLEMENTED                                               \
	(RADIANT_BLE_CPS_F_BALANCE | RADIANT_BLE_CPS_F_TORQUE | RADIANT_BLE_CPS_F_WHEEL | \
	 RADIANT_BLE_CPS_F_CRANK | RADIANT_BLE_CPS_F_ENERGY |                             \
	 RADIANT_BLE_CPS_F_OFFSET_IND | RADIANT_BLE_CPS_F_OFFSET_COMP |                   \
	 RADIANT_BLE_CPS_F_MULTI_LOCATION | RADIANT_BLE_CPS_F_CRANK_LENGTH |              \
	 RADIANT_BLE_CPS_F_CONTEXT_TORQUE | RADIANT_BLE_CPS_F_DIST_NOT_FOR_USE |          \
	 RADIANT_BLE_CPS_F_DIST_FOR_USE)

/* ── Control Point op codes (CPS 1.1) ───────────────────────────────────── */
/* 0x01..0x03 and the Response Code 0x20 are RADIANT_BLE_CPS_OP_* in
 * radiant_ble_sc.h. */
#define RADIANT_BLE_CPS_OP_SET_CRANK_LENGTH     0x04u
#define RADIANT_BLE_CPS_OP_REQUEST_CRANK_LENGTH 0x05u
#define RADIANT_BLE_CPS_OP_SET_CHAIN_LENGTH     0x06u
#define RADIANT_BLE_CPS_OP_REQUEST_CHAIN_LENGTH 0x07u
#define RADIANT_BLE_CPS_OP_SET_CHAIN_WEIGHT     0x08u
#define RADIANT_BLE_CPS_OP_REQUEST_CHAIN_WEIGHT 0x09u
#define RADIANT_BLE_CPS_OP_SET_SPAN_LENGTH      0x0Au
#define RADIANT_BLE_CPS_OP_REQUEST_SPAN_LENGTH  0x0Bu
#define RADIANT_BLE_CPS_OP_START_OFFSET_COMP    0x0Cu
#define RADIANT_BLE_CPS_OP_MASK_CONTENT         0x0Du
#define RADIANT_BLE_CPS_OP_REQUEST_SAMPLING     0x0Eu
#define RADIANT_BLE_CPS_OP_REQUEST_CAL_DATE     0x0Fu
#define RADIANT_BLE_CPS_OP_START_ENHANCED_OFFSET 0x10u

/* Crank length, 1/2 mm: 110.0 .. 236.5 mm (ANT+ Bicycle Power Rev 5.1
 * section 15.2.1; see the Control Point notes above). */
#define RADIANT_BLE_CPS_CRANK_MIN_HALF_MM 220u
#define RADIANT_BLE_CPS_CRANK_MAX_HALF_MM 473u

/* The longest measurement this encoder writes: flags 2 + power 2 + balance 1
 * + torque 2 + wheel 6 + crank 4 + energy 2. */
#define RADIANT_BLE_CPS_MEAS_MAX 19u
/* The longest Control Point response: Request Supported Sensor Locations
 * with every location. */
#define RADIANT_BLE_CPS_CP_RSP_MAX (3u + RADIANT_BLE_SC_LOCATIONS_MAX)

/* One measurement, as the publisher's snapshot states it. A field is sent
 * only when its *_present flag is set AND the sensor's Feature word supports
 * it (radiant_ble_cps_encode() drops the rest). */
struct radiant_ble_cps_meas {
	int16_t power_w;              /* Instantaneous Power, mandatory */

	bool balance_present;
	uint8_t balance_half_pct;     /* 1/2 %, the reference pedal's share */
	bool balance_left_ref;        /* flag bit 1: the reference is the left pedal */

	bool torque_present;
	uint16_t acc_torque_32nm;     /* 1/32 N.m, wraps */
	bool torque_crank_source;     /* flag bit 3 */

	bool wheel_present;
	uint32_t wheel_revs;
	uint16_t wheel_time_2048;     /* 1/2048 s, wraps */

	bool crank_present;
	uint16_t crank_revs;          /* wraps */
	uint16_t crank_time_1024;     /* 1/1024 s, wraps */

	bool energy_present;
	uint16_t energy_kj;

	bool offset_indicator;        /* flag bit 12 (needs feature bit 8) */
};

/*
 * Encode one Cycling Power Measurement into buf[0..cap). Pure. Fields whose
 * Feature bit `features` lacks are left out (flag clear), whatever *_present
 * says. Returns the length, -EINVAL for NULL, -ENOMEM when cap is too small
 * for what is sent.
 */
int radiant_ble_cps_encode(const struct radiant_ble_cps_meas *m, uint32_t features,
			   uint8_t *buf, size_t cap);

/* Whether a feature word only promises what is implemented here
 * (RADIANT_BLE_CPS_F_IMPLEMENTED) and does not use the reserved Distributed
 * System Support value (bits 20-21 = 11). No other dependency between bits
 * is checked. */
bool radiant_ble_cps_features_valid(uint32_t features);

/* Whether `half_mm` is a crank length Set Crank Length accepts. */
bool radiant_ble_cps_crank_length_valid(uint16_t half_mm);

/* The sensor, as the Control Point sees it. */
struct radiant_ble_cps_sensor {
	uint32_t features;
	const uint8_t *locations;     /* the supported Sensor Locations */
	uint8_t n_locations;
};

/* The shared core's view of a CPS sensor (Set Cumulative Value needs Wheel
 * Revolution Data; the location procedures need Multiple Sensor Locations). */
struct radiant_ble_sc_sensor radiant_ble_cps_sc_sensor(const struct radiant_ble_cps_sensor *s);

enum radiant_ble_cps_action {
	RADIANT_BLE_CPS_ACT_NONE = 0,          /* answer `result` as it is */
	RADIANT_BLE_CPS_ACT_SET_CUMULATIVE,    /* wheel revolutions = cumulative */
	RADIANT_BLE_CPS_ACT_SET_LOCATION,      /* location */
	RADIANT_BLE_CPS_ACT_SET_CRANK_LENGTH,  /* crank_length */
	RADIANT_BLE_CPS_ACT_REQUEST_CRANK_LENGTH, /* answer with the length */
	RADIANT_BLE_CPS_ACT_START_OFFSET,      /* start it; answer later */
};

struct radiant_ble_cps_cp_decision {
	uint8_t att_err;    /* non-zero: refuse the write, no response */
	enum radiant_ble_cps_action action;
	uint8_t request_op;
	uint8_t result;     /* SUCCESS for an action until the caller runs it */
	uint32_t cumulative;
	uint8_t location;
	uint16_t crank_length; /* 1/2 mm */
};

/*
 * THE DECISION. Pure. radiant_ble_sc_cp_decide() with the CPS dialect first
 * (empty write, procedure in progress, indications off, the common ops),
 * then this layer's op codes; see the header comment for the table.
 */
struct radiant_ble_cps_cp_decision
radiant_ble_cps_cp_decide(const struct radiant_ble_cps_sensor *s, const uint8_t *data,
			  size_t len, bool indications_enabled, bool in_progress);

/*
 * The response to a decision once its action ran: [0x20, request_op, result,
 * params...]. Params: the location list after a successful Request Supported
 * Sensor Locations, the UINT16 `value` after a successful Request Crank
 * Length or Start Offset Compensation (SINT16 bits), nothing otherwise.
 * Returns the length, -EINVAL (NULL, or a decision with an ATT error),
 * -ENOMEM.
 */
int radiant_ble_cps_cp_respond(const struct radiant_ble_cps_sensor *s,
			       const struct radiant_ble_cps_cp_decision *dec, uint16_t value,
			       uint8_t *buf, size_t cap);

/* ── GATT glue (radiant_ble_cps.c, CONFIG_RADIANT_BLE_CPS) ─────────────── */

/*
 * The application's side of the Control Point. Each runs in the Bluetooth
 * host's thread (the write handler); every callback may be NULL only when
 * its Feature bit is clear. Return 0 or a negative errno
 * (radiant_ble_sc_result_for() maps it to a result).
 */
struct radiant_ble_cps_ops {
	int (*set_cumulative)(uint32_t wheel_revs, void *user);  /* F_WHEEL */
	int (*set_location)(uint8_t location, void *user);       /* F_MULTI_LOCATION */
	int (*set_crank_length)(uint16_t half_mm, void *user);   /* F_CRANK_LENGTH */
	uint16_t (*get_crank_length)(void *user);                /* F_CRANK_LENGTH */
	/* F_OFFSET_COMP. 0: started, the result follows through
	 * radiant_ble_cps_offset_done() (it may be called from inside this
	 * callback). An error answers Operation Failed (or its mapping) at
	 * once. */
	int (*start_offset_compensation)(void *user);
};

struct radiant_ble_cps_cfg {
	uint32_t features;        /* radiant_ble_cps_features_valid() */
	const uint8_t *locations; /* supported locations; copied */
	uint8_t n_locations;      /* 1..RADIANT_BLE_SC_LOCATIONS_MAX */
	uint8_t location;         /* the current one, one of `locations` */
	const struct radiant_ble_cps_ops *ops;
	void *user;
};

/* Configure the service before advertising. -EINVAL for an invalid feature
 * word, location list or missing callback. Until it succeeds the feature
 * word reads 0, nothing is notified, and every Control Point op is Op Code
 * Not Supported. */
int radiant_ble_cps_init(const struct radiant_ble_cps_cfg *cfg);

/* True while a connected peer has Measurement notifications on. */
bool radiant_ble_cps_subscribed(void);

/* Notify `m` to every subscribed connection. Returns how many accepted it,
 * 0 for none, or the encoder's negative errno. Thread context. */
int radiant_ble_cps_notify(const struct radiant_ble_cps_meas *m);

/* The result of a Start Offset Compensation the ops started: indicated as
 * Success with `raw_offset`, or Operation Failed. Any thread; the indication
 * goes out from the system workqueue. Ignored when none is pending. */
void radiant_ble_cps_offset_done(bool success, int16_t raw_offset);

/* The current Sensor Location (after Update Sensor Location). */
uint8_t radiant_ble_cps_location(void);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_BLE_CPS_H_ */
