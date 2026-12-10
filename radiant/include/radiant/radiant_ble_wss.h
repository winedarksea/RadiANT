/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_wss.h - the Bluetooth SIG Weight Scale Service (WSS 1.0,
 * 0x181D), for a scale that also broadcasts ANT+ 0x77: Weight Measurement
 * (0x2A9D, INDICATE) and Weight Scale Feature (0x2A9E, read).
 *
 * Neither Zephyr nor NCS ships WSS. apps/scale carried a hand-written one
 * (3 fixed bytes, no tests, none of the RADIANT_BLE plumbing); this is it,
 * as a pure encoder plus GATT glue in the HRS style.
 *
 * ─── Weight Measurement ────────────────────────────────────────────────────
 *
 *   flags uint8
 *     bit 0  Measurement Units: 0 SI (kg, m), 1 Imperial (lb, in)
 *     bit 1  Time Stamp present
 *     bit 2  User ID present
 *     bit 3  BMI and Height present (the pair)
 *   Weight     uint16  SI 0.005 kg, Imperial 0.01 lb; 0xFFFF = Measurement
 *                      Unsuccessful (WSS 1.0, not in the GSS text
 *                      [recalled, unverified])
 *   Time Stamp 7 bytes  Date Time: year uint16, month, day, hours, minutes,
 *                      seconds
 *   User ID    uint8   255 = unknown user
 *   BMI        uint16  0.1 kg/m2
 *   Height     uint16  SI 0.001 m, Imperial 0.1 in
 *
 * At most 15 bytes: one notification at the default ATT_MTU.
 *
 * Measurement Unsuccessful: the encoder sends the flags (units only) and
 * 0xFFFF, and none of the optional fields - a failed reading has no BMI and
 * no user to attribute it to.
 *
 * ─── Weight Scale Feature ──────────────────────────────────────────────────
 *
 *   uint32: bit 0 Time Stamp supported, bit 1 Multiple Users supported,
 *   bit 2 BMI supported, bits 3..6 Weight Measurement Resolution, bits 7..9
 *   Height Measurement Resolution, the rest reserved.
 *
 *   Weight resolution codes: 0 not specified, 1 0.5 kg / 1 lb, 2 0.2 kg /
 *   0.5 lb, 3 0.1 kg / 0.2 lb, 4 0.05 kg / 0.1 lb, 5 0.02 kg / 0.05 lb,
 *   6 0.01 kg / 0.02 lb, 7 0.005 kg / 0.01 lb.
 *   Height resolution codes: 0 not specified, 1 0.01 m / 1 in, 2 0.005 m /
 *   0.5 in, 3 0.001 m / 0.1 in.
 *
 * The encoders are kernel-free (radiant_ble_wss_encode.c), compiled
 * unmodified by apps/scale/tests/wss on native_sim. radiant_ble_wss.c is the
 * GATT glue (CONFIG_RADIANT_BLE_WSS).
 */
#ifndef RADIANT_BLE_WSS_H_
#define RADIANT_BLE_WSS_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Weight Measurement flags. */
#define RADIANT_BLE_WSS_FLAG_IMPERIAL   0x01u
#define RADIANT_BLE_WSS_FLAG_TIME_STAMP 0x02u
#define RADIANT_BLE_WSS_FLAG_USER_ID    0x04u
#define RADIANT_BLE_WSS_FLAG_BMI_HEIGHT 0x08u

/* The Weight field's "Measurement Unsuccessful". */
#define RADIANT_BLE_WSS_WEIGHT_UNSUCCESSFUL 0xFFFFu
/* User ID "unknown user". */
#define RADIANT_BLE_WSS_USER_UNKNOWN 0xFFu

#define RADIANT_BLE_WSS_MEAS_MAX 15u

/* Weight Scale Feature bits. */
#define RADIANT_BLE_WSS_FEAT_TIME_STAMP  (1u << 0)
#define RADIANT_BLE_WSS_FEAT_MULTI_USER  (1u << 1)
#define RADIANT_BLE_WSS_FEAT_BMI         (1u << 2)
#define RADIANT_BLE_WSS_FEAT_WEIGHT_RES_SHIFT 3u
#define RADIANT_BLE_WSS_FEAT_HEIGHT_RES_SHIFT 7u

/* Date Time (0x2A08), as the Time Stamp field carries it. Year 0 / month 0
 * / day 0 mean "not known" in Date Time; the encoder sends what it is
 * given. */
struct radiant_ble_wss_time {
	uint16_t year;
	uint8_t month;
	uint8_t day;
	uint8_t hours;
	uint8_t minutes;
	uint8_t seconds;
};

struct radiant_ble_wss_meas {
	bool imperial;
	/* Wire units: 0.005 kg (SI) or 0.01 lb (Imperial), or
	 * RADIANT_BLE_WSS_WEIGHT_UNSUCCESSFUL. The helpers below convert. */
	uint16_t weight;
	bool has_time;
	struct radiant_ble_wss_time time;
	bool has_user;
	uint8_t user_id;
	bool has_bmi_height;
	uint16_t bmi_deci;   /* 0.1 kg/m2 */
	uint16_t height;     /* 0.001 m (SI) or 0.1 in (Imperial) */
};

/* Encode one Weight Measurement. Returns the length, -EINVAL for a NULL
 * argument, -ENOMEM when cap cannot hold it. */
int radiant_ble_wss_encode(const struct radiant_ble_wss_meas *m, uint8_t *buf, size_t cap);

/* A weight in 0.01 kg (the ANT+ scale profile's unit) as the SI Weight
 * field (0.005 kg): x2. Above 327.67 kg (or the ANT+ "computing"/"invalid"
 * codes, which are above it) it is RADIANT_BLE_WSS_WEIGHT_UNSUCCESSFUL. */
uint16_t radiant_ble_wss_weight_si(uint32_t kg_100);

/* The same weight as the Imperial field (0.01 lb), rounded to nearest;
 * unsuccessful when it does not fit (above 655.34 lb). */
uint16_t radiant_ble_wss_weight_imperial(uint32_t kg_100);

/* The Weight Measurement Resolution code for a scale whose resolution is
 * `res_10g` x 0.01 kg: the code naming exactly that step, else 0 (not
 * specified). 1 -> 6 (0.01 kg), 10 -> 3 (0.1 kg), 50 -> 1 (0.5 kg). */
uint8_t radiant_ble_wss_weight_res_code(uint32_t res_10g);

/* The Feature value. Codes above their field's range are masked. */
uint32_t radiant_ble_wss_feature(bool time_stamp, bool multi_user, bool bmi,
				 uint8_t weight_res_code, uint8_t height_res_code);

/* True when every optional field `m` carries has its Feature bit set: Time
 * Stamp needs Time Stamp Supported, User ID needs Multiple Users Supported,
 * BMI and Height need BMI Supported. An unsuccessful measurement carries no
 * optional field, so it always fits. False for a NULL `m`. */
bool radiant_ble_wss_meas_fits_feature(const struct radiant_ble_wss_meas *m, uint32_t feature);

/* ── GATT glue (radiant_ble_wss.c, CONFIG_RADIANT_BLE_WSS) ──────────────── */

/*
 * The service holds ONE reading - the last stable result - and indicates it
 * (encrypted links only: the CCC needs encryption to be written) ONCE PER
 * PEER:
 *   - each subscribed, encrypted link gets the held reading once, whenever it
 *     subscribes or encrypts - a second or a late collector included;
 *   - a peer that confirmed it is remembered by address (the identity address
 *     for a bonded peer) until the next reading or a clear, so its reconnect
 *     does not repeat it;
 *   - without a Time Stamp, a held reading expires after
 *     CONFIG_RADIANT_BLE_WSS_HOLD_S (it would otherwise be attributed to the
 *     moment it arrives);
 *   - one indication in flight at a time, sent from the system workqueue,
 *     never from the caller's thread or a Bluetooth callback;
 *   - a transient send failure (no buffer, busy) is retried after 100 ms,
 *     doubling to 1.6 s, up to 8 times; a refused or unconfirmed indication
 *     is not retried on that link until its subscription or security changes.
 * On connection the service asks for security (bt_conn_set_security L2), so
 * a phone pairs - inside the pairing window, with
 * CONFIG_RADIANT_BLE_PAIRING_WINDOW - before it tries the CCC.
 */

/* The Feature value read by collectors. Defaults to 0 (nothing supported,
 * resolution not specified). Any time. */
void radiant_ble_wss_set_feature(uint32_t feature);

/* Hold `m` as the new reading; the work item indicates it. Returns 0, or
 * -EINVAL for NULL or a field the Feature value does not declare
 * (radiant_ble_wss_meas_fits_feature()). Thread context. */
int radiant_ble_wss_measurement(const struct radiant_ble_wss_meas *m);

/* Drop the held reading (step-off before stable, a zero, a new weigh-in
 * starting): it is not sent to anyone again. An indication of it already in
 * flight can still land. Thread context. */
void radiant_ble_wss_clear(void);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_BLE_WSS_H_ */
