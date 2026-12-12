/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_cscs.h - the Bluetooth SIG Cycling Speed and Cadence Service
 * (CSCS 1.0), for a speed and/or cadence sensor that also broadcasts ANT+
 * Bike Speed and Cadence (radiant_profile_bsc_tx.h). Neither Zephyr nor NCS
 * ships a CSCS library (Zephyr's peripheral_csc is a sample).
 *
 * The service (CSCS 1.0 section 3):
 *   - CSC Measurement (0x2A5B), notify: Flags, then Cumulative Wheel
 *     Revolutions (uint32) + Last Wheel Event Time (uint16, 1/1024 s) when
 *     bit 0 is set, then Cumulative Crank Revolutions (uint16) + Last Crank
 *     Event Time (uint16, 1/1024 s) when bit 1 is set;
 *   - CSC Feature (0x2A5C), read: bit 0 Wheel Revolution Data, bit 1 Crank
 *     Revolution Data, bit 2 Multiple Sensor Locations;
 *   - Sensor Location (0x2A5D), read;
 *   - SC Control Point (0x2A55), write + indicate: present when wheel data
 *     or multiple locations are supported (mandatory then, excluded
 *     otherwise). Decided by radiant_ble_sc's core with the SC dialect
 *     (Response Code 0x10, ATT 0x80 Procedure Already In Progress, 0x81 CCC
 *     Improperly Configured). Set Cumulative Value sets the wheel
 *     revolution count; Start Sensor Calibration is not part of CSCS and is
 *     answered Op Code Not Supported.
 *
 * The features are build-time (CONFIG_RADIANT_BLE_CSCS_WHEEL / _CRANK /
 * _MULTI_LOCATION), because they decide the GATT table and a bonded phone
 * caches it (the database hash covers the change).
 *
 * The encoder is pure (radiant_ble_cscs_encode.c) and is compiled unmodified
 * by radiant/tests/sensor on native_sim; radiant_ble_cscs.c is the GATT glue.
 */
#ifndef RADIANT_BLE_CSCS_H_
#define RADIANT_BLE_CSCS_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* CSC Measurement flags. */
#define RADIANT_BLE_CSCS_FLAG_WHEEL 0x01u
#define RADIANT_BLE_CSCS_FLAG_CRANK 0x02u

/* CSC Feature bits. */
#define RADIANT_BLE_CSCS_FEAT_WHEEL       0x0001u
#define RADIANT_BLE_CSCS_FEAT_CRANK       0x0002u
#define RADIANT_BLE_CSCS_FEAT_MULTI_LOC   0x0004u

/* Flags + wheel (6) + crank (4). */
#define RADIANT_BLE_CSCS_MEAS_MAX 11u

/* radiant_sensor_settings keys the GATT glue persists under. */
#define RADIANT_BLE_CSCS_KEY_WHEEL "csc_wheel" /* uint32 LE */
#define RADIANT_BLE_CSCS_KEY_LOC   "csc_loc"   /* uint8 */

struct radiant_ble_cscs_meas {
	bool     wheel_present;
	uint32_t wheel_revs;      /* cumulative, wraps */
	uint16_t wheel_time_1024; /* last wheel event */
	bool     crank_present;
	uint16_t crank_revs;      /* cumulative, wraps */
	uint16_t crank_time_1024; /* last crank event */
};

/* Encode one CSC Measurement. Returns the length (1, 5, 7 or 11), -EINVAL
 * for NULL, -ENOMEM when cap is too small. */
int radiant_ble_cscs_encode(const struct radiant_ble_cscs_meas *m, uint8_t *buf, size_t cap);

/* The CSC Feature value. */
uint16_t radiant_ble_cscs_feature(bool wheel, bool crank, bool multi_location);

/* ── GATT glue (radiant_ble_cscs.c, CONFIG_RADIANT_BLE_CSCS) ────────────── */

struct radiant_ble_cscs_sensor {
	/* Supported Sensor Locations (RADIANT_BLE_SC_LOC_*). With
	 * CONFIG_RADIANT_BLE_CSCS_MULTI_LOCATION at least two; otherwise one
	 * (or none: then `location` alone). Must outlive the registration. */
	const uint8_t *locations;
	uint8_t n_locations;
	/* Sensor Location at boot, unless a stored one replaces it. */
	uint8_t location;
	/* Set Cumulative Value: set the publisher's wheel count
	 * (radiant_sensor_csc_set_cumulative()). Return 0, or an errno that
	 * radiant_ble_sc_result_for() turns into the result. Called from the
	 * system workqueue - and once from radiant_ble_cscs_register() itself,
	 * with a stored count - so drive the publisher from the system
	 * workqueue too. NULL with wheel data refuses the procedure as
	 * Operation Failed. */
	int (*set_cumulative)(uint32_t wheel_revs, void *ctx);
	/* Optional: the location changed over the Control Point. */
	void (*location_changed)(uint8_t location, void *ctx);
	void *ctx;
};

/*
 * Register the sensor (once; -EALREADY after). The service keeps the pointer,
 * not a copy: `s` must outlive the registration, so pass a static, not a
 * compound literal or a local. Checks the locations against
 * the build's features (-EINVAL). With CONFIG_RADIANT_SENSOR_SETTINGS, a
 * stored location (if still supported) replaces `location` and a stored wheel
 * count is handed to set_cumulative(): call it after settings_load().
 */
int radiant_ble_cscs_register(const struct radiant_ble_cscs_sensor *s);

/*
 * Record the lifetime wheel count as a running value (with
 * CONFIG_RADIANT_SENSOR_SETTINGS; a no-op without): written on a disconnect
 * and, with CONFIG_RADIANT_BLE_CSCS_PERSIST_S > 0, at most every that many
 * seconds while it changes. radiant_ble_cscs_notify() calls it; call it from
 * the tick as well (radiant_sensor_csc_wheel_total()) so a ride with no BLE
 * collector is recorded too.
 *
 * THE RESIDUAL WINDOW: after a power cut the restored count lags by the
 * revolutions since the last write - up to PERSIST_S (+ FLUSH_MIN_S) of
 * riding - so a collector that keeps its own baseline across the power cut
 * sees the count go backwards once. A disconnect (the usual case: the sensor
 * is gone from the collector's view) writes the exact count.
 * System workqueue (the publisher's context).
 */
void radiant_ble_cscs_record_wheel(uint32_t wheel_revs);

/* The current Sensor Location. */
uint8_t radiant_ble_cscs_location(void);

/* True while a connected peer has notifications on CSC Measurement. */
bool radiant_ble_cscs_subscribed(void);

/*
 * Notify `m` to every subscribed connection; parts the build does not
 * support are dropped. Returns how many connections accepted it, or a
 * negative errno when none did and the encode failed. With
 * CONFIG_RADIANT_SENSOR_SETTINGS the wheel count is recorded
 * (radiant_ble_cscs_record_wheel()). Thread context only.
 *
 * One Control Point procedure is in flight at a time across ALL connections
 * (from the accepted write until its indication is confirmed): a second
 * collector writing meanwhile gets ATT 0x80 Procedure Already In Progress.
 */
int radiant_ble_cscs_notify(const struct radiant_ble_cscs_meas *m);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_BLE_CSCS_H_ */
