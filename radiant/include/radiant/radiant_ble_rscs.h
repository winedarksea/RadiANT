/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_rscs.h - the Bluetooth SIG Running Speed and Cadence Service
 * (RSCS 1.0, 0x1814), for a running sensor (a foot pod, a treadmill) that
 * also broadcasts ANT+ SDM 0x7C.
 *
 * WHY NOT NCS'S bt_rscs. nrf/subsys/bluetooth/services/rscs.c is NCS-only
 * (stock Zephyr has no RSCS), and it publishes its service through a static
 * BT_GATT_SERVICE_DEFINE whether or not bt_rscs_init() is ever called, so a
 * build that forgot the init advertised features and a location read from
 * zeroed memory. Here the Feature bits, the Sensor Location and the supported
 * locations are Kconfig (CONFIG_RADIANT_BLE_RSCS_*): what the GATT table says
 * is fixed at build time, there is no init to forget, and
 * radiant_ble_rscs_register() only attaches the Control Point actions.
 *
 * THE SERVICE (RSCS 1.0 section 3):
 *   - RSC Measurement (0x2A53), notify, with its CCC;
 *   - RSC Feature (0x2A54), read;
 *   - Sensor Location (0x2A5D), read (optional in RSCS unless Multiple
 *     Sensor Locations is supported; always present here, as it was with
 *     bt_rscs);
 *   - SC Control Point (0x2A55), write + indicate, with its CCC - present
 *     only when one of Total Distance, Sensor Calibration or Multiple Sensor
 *     Locations is supported (RSCS 1.0 Table 3.1: excluded otherwise). The
 *     decision is radiant_ble_sc_cp_decide() with the SC dialect
 *     (<radiant/radiant_ble_sc.h>), shared with CSCS.
 *
 * Open permissions, as RSCS specifies none.
 *
 * THE UNITS (RSC Measurement, GATT Specification Supplement):
 *   flags   UINT8   bit 0 Instantaneous Stride Length present,
 *                   bit 1 Total Distance present,
 *                   bit 2 Walking (0) or Running (1) status
 *   speed   UINT16  1/256 m/s
 *   cadence UINT8   1/min - steps per minute (RSCS practice; the GSS says
 *                   only 1/min). ANT+ SDM and FE-C count strides; one
 *                   stride is two steps
 *   stride  UINT16  1/100 m (present with bit 0)
 *   total   UINT32  1/10 m, NOT metres (present with bit 1)
 *
 * The encoder and the unit helpers are pure (radiant_ble_rscs_encode.c, no
 * kernel, no Bluetooth host) and compiled unmodified by radiant/tests/sensor
 * and apps/treadmill/tests/pages on native_sim. radiant_ble_rscs.c is the
 * GATT glue.
 */
#ifndef RADIANT_BLE_RSCS_H_
#define RADIANT_BLE_RSCS_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* RSC Measurement flags. */
#define RADIANT_BLE_RSCS_FLAG_STRIDE  0x01u /* Instantaneous Stride Length present */
#define RADIANT_BLE_RSCS_FLAG_TOTAL   0x02u /* Total Distance present */
#define RADIANT_BLE_RSCS_FLAG_RUNNING 0x04u /* 1 Running, 0 Walking */

/* RSC Feature bits (UINT16). */
#define RADIANT_BLE_RSCS_FEAT_STRIDE      0x0001u /* Instantaneous Stride Length */
#define RADIANT_BLE_RSCS_FEAT_TOTAL       0x0002u /* Total Distance */
#define RADIANT_BLE_RSCS_FEAT_WALK_RUN    0x0004u /* Walking or Running Status */
#define RADIANT_BLE_RSCS_FEAT_CALIBRATION 0x0008u /* Sensor Calibration Procedure */
#define RADIANT_BLE_RSCS_FEAT_MULTI_LOC   0x0010u /* Multiple Sensor Locations */

/* Flags + speed + cadence + stride + total: the longest measurement. */
#define RADIANT_BLE_RSCS_MEAS_MAX 10u
/* Flags + speed + cadence: the shortest. */
#define RADIANT_BLE_RSCS_MEAS_MIN 4u

/* The conventional walking/running split, 2.2 m/s (~7.9 km/h). A display
 * hint, not a measurement: a sensor that knows better says so itself. */
#define RADIANT_BLE_RSCS_RUNNING_MM_S 2200u

/* One measurement. A field the sensor's Feature does not claim is never
 * encoded, whatever its `_present` says (and the running bit is sent only
 * with Walking or Running Status). */
struct radiant_ble_rscs_meas {
	uint16_t speed_256;   /* 1/256 m/s */
	uint8_t cadence_spm;  /* steps per minute */
	bool stride_present;
	uint16_t stride_cm;   /* 1/100 m */
	bool total_present;
	uint32_t total_dm;    /* 1/10 m */
	bool running;
};

/*
 * Encode one RSC Measurement into buf[0..cap). Pure. `features` is the
 * sensor's RSC Feature value (RADIANT_BLE_RSCS_FEAT_*): it masks the
 * optional fields. Returns the length, -EINVAL for NULL, or -ENOMEM when
 * cap is too small.
 */
int radiant_ble_rscs_encode(const struct radiant_ble_rscs_meas *m, uint16_t features,
			    uint8_t *buf, size_t cap);

/* ── Unit helpers (moved from apps/treadmill/src/treadmill_state.c) ────── */

/* mm/s to 1/256 m/s, rounded to nearest, saturating at 0xFFFF. */
uint16_t radiant_ble_rscs_speed_from_mm_s(uint32_t mm_s);

/*
 * Strides per minute in 1/16 (ANT+ SDM's unit, FE-C's after rounding) to
 * STEPS per minute: twice the strides, doubled BEFORE rounding (85.5
 * strides/min is 171 steps, not 172), saturating at 255. NCS's rscs.h
 * comments the field as "1 unit = 1 stride/minute"; its own sample
 * simulates 150-180, which is steps, and steps is what clients expect.
 */
uint8_t radiant_ble_rscs_cadence_from_strides16(uint32_t strides_min_16);

/* Millimetres to 1/10 m (NOT metres - rscs.h's "1 unit = 1 meter" is
 * wrong), truncated, wrapping at 32 bits as the field does. */
uint32_t radiant_ble_rscs_total_distance_dm(uint64_t distance_mm);

/*
 * Instantaneous stride length in 1/100 m from speed and cadence: one
 * stride's distance at the current rate, rounded to nearest, saturating at
 * 0xFFFF. 0 when the cadence is 0 (no stride to measure).
 */
uint16_t radiant_ble_rscs_stride_cm(uint32_t speed_mm_s, uint32_t strides_min_16);

/* ── GATT glue (radiant_ble_rscs.c, CONFIG_RADIANT_BLE_RSCS) ───────────── */

/*
 * The SC Control Point actions. Every member may be NULL. They run in the
 * Bluetooth RX thread: hand the work to your own context when the state they
 * touch belongs to another. In particular radiant_sensor_rsc is
 * single-context: a set_cumulative that feeds it must hop to the publisher's
 * context (work item, message queue) and call radiant_sensor_rsc_set_total()
 * there, never from this callback.
 *
 *   set_cumulative: a client set Total Distance (1/10 m). Return 0 to
 *     accept; -ENOTSUP answers Op Code Not Supported, -EINVAL / -ERANGE
 *     Invalid Parameter, anything else Operation Failed. NULL answers
 *     Operation Failed.
 *   calibrate: start the sensor calibration (CONFIG_RADIANT_BLE_RSCS_
 *     CALIBRATION). Same return rule; NULL answers Operation Failed.
 *   location_changed: a client chose a supported location (already stored,
 *     and persisted with CONFIG_RADIANT_SENSOR_SETTINGS).
 */
struct radiant_ble_rscs_ops {
	int (*set_cumulative)(uint32_t total_dm, void *user);
	int (*calibrate)(void *user);
	void (*location_changed)(uint8_t location, void *user);
	void *user;
};

/* Attach the actions. Optional: without them the service still serves its
 * Kconfig Feature and location and refuses the procedures that need an
 * action. -EINVAL for NULL. Call before advertising starts. */
int radiant_ble_rscs_register(const struct radiant_ble_rscs_ops *ops);

/* The RSC Feature value this build serves (from Kconfig). */
uint16_t radiant_ble_rscs_features(void);

/* The current Sensor Location. */
uint8_t radiant_ble_rscs_location(void);

/*
 * With CONFIG_RADIANT_SENSOR_SETTINGS: restore the persisted Sensor Location
 * (when still a supported one). Call after settings_load(). 0, or -ENOENT
 * when nothing is stored or it is no longer supported; -ENOTSUP without
 * the settings helper.
 */
int radiant_ble_rscs_restore(void);

/*
 * With CONFIG_RADIANT_BLE_RSCS_PERSIST_TOTAL: the Total Distance last
 * notified or set (1/10 m), as restored by settings_load(). The application
 * seeds its accumulator with it (radiant_sensor_rsc_set_total()). 0, -ENOENT,
 * or -ENOTSUP when not built.
 */
int radiant_ble_rscs_stored_total(uint32_t *total_dm);

/* True while at least one connected peer has notifications enabled on the
 * RSC Measurement characteristic. */
bool radiant_ble_rscs_subscribed(void);

/*
 * Notify `m` to every subscribed connection (the record is at most 10
 * bytes: it fits any ATT MTU). Returns 0 when sent (or nobody subscribed),
 * -EINVAL for NULL, or bt_gatt_notify()'s error. With
 * CONFIG_RADIANT_BLE_RSCS_PERSIST_TOTAL a present Total Distance is also
 * kept as a running value (written on a disconnect, rate-limited).
 * Thread context only.
 */
int radiant_ble_rscs_notify(const struct radiant_ble_rscs_meas *m);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_BLE_RSCS_H_ */
