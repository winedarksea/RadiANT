/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_bcs.h - the Body Composition Measurement record (0x2A9C) of
 * the Bluetooth SIG Body Composition Service (BCS 1.0, 0x181B), and its
 * Feature value (0x2A9B). ENCODER ONLY (CONFIG_RADIANT_BLE_BCS, off by
 * default): no GATT service is registered. The ANT+ scale profile already
 * carries hydration and body fat, so a scale product that wants BCS beside
 * WSS adds its own service around this encoder.
 *
 *   flags uint16
 *     bit 0  Measurement Units: 0 SI, 1 Imperial
 *     bit 1  Time Stamp present          bit 7  Soft Lean Mass present
 *     bit 2  User ID present             bit 8  Body Water Mass present
 *     bit 3  Basal Metabolism present    bit 9  Impedance present
 *     bit 4  Muscle Percentage present   bit 10 Weight present
 *     bit 5  Muscle Mass present         bit 11 Height present
 *     bit 6  Fat Free Mass present       bit 12 Multiple Packet Measurement
 *   Body Fat Percentage uint16 0.1 %       (mandatory)
 *   Time Stamp 7 bytes, User ID uint8, Basal Metabolism uint16 kJ,
 *   Muscle Percentage uint16 0.1 %, then the masses (Muscle, Fat Free, Soft
 *   Lean, Body Water) and Weight, each uint16 0.005 kg / 0.01 lb, Impedance
 *   uint16 0.1 ohm (between Body Water Mass and Weight), Height uint16
 *   0.001 m / 0.1 in.
 *   Body Fat Percentage 0xFFFF is Measurement Unsuccessful (BCS 1.0; not in
 *   the GSS text [recalled, unverified]).
 *   Impedance: the GSS 2025 text says 0.1 ohm while its represented-values
 *   line says d = -2; 0.1 ohm is kept here (it matches BCS 1.0's table).
 *
 * Every field: 30 bytes, over the 20-byte default notification payload. BCS
 * then splits the record (flag bit 12); this encoder does not, it returns
 * -ENOMEM when cap cannot hold what the flags select. Reserved bits 13..15
 * are -EINVAL.
 *
 * Kernel-free (radiant_ble_bcs_encode.c); apps/scale/tests/wss runs it.
 */
#ifndef RADIANT_BLE_BCS_H_
#define RADIANT_BLE_BCS_H_

#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_ble_wss.h> /* struct radiant_ble_wss_time */

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_BLE_BCS_FLAG_IMPERIAL       (1u << 0)
#define RADIANT_BLE_BCS_FLAG_TIME_STAMP     (1u << 1)
#define RADIANT_BLE_BCS_FLAG_USER_ID        (1u << 2)
#define RADIANT_BLE_BCS_FLAG_BASAL_METAB    (1u << 3)
#define RADIANT_BLE_BCS_FLAG_MUSCLE_PCT     (1u << 4)
#define RADIANT_BLE_BCS_FLAG_MUSCLE_MASS    (1u << 5)
#define RADIANT_BLE_BCS_FLAG_FAT_FREE_MASS  (1u << 6)
#define RADIANT_BLE_BCS_FLAG_SOFT_LEAN_MASS (1u << 7)
#define RADIANT_BLE_BCS_FLAG_BODY_WATER     (1u << 8)
#define RADIANT_BLE_BCS_FLAG_IMPEDANCE      (1u << 9)
#define RADIANT_BLE_BCS_FLAG_WEIGHT         (1u << 10)
#define RADIANT_BLE_BCS_FLAG_HEIGHT         (1u << 11)
#define RADIANT_BLE_BCS_FLAG_MULTI_PACKET   (1u << 12)
#define RADIANT_BLE_BCS_FLAG_RESERVED       0xE000u

#define RADIANT_BLE_BCS_FAT_UNSUCCESSFUL 0xFFFFu
#define RADIANT_BLE_BCS_MEAS_MAX 30u

/* Body Composition Feature bits 0..10; bits 11..14 are the Mass and bits
 * 15..17 the Height Measurement Resolution, coded as WSS's. */
#define RADIANT_BLE_BCS_FEAT_TIME_STAMP     (1u << 0)
#define RADIANT_BLE_BCS_FEAT_MULTI_USER     (1u << 1)
#define RADIANT_BLE_BCS_FEAT_BASAL_METAB    (1u << 2)
#define RADIANT_BLE_BCS_FEAT_MUSCLE_PCT     (1u << 3)
#define RADIANT_BLE_BCS_FEAT_MUSCLE_MASS    (1u << 4)
#define RADIANT_BLE_BCS_FEAT_FAT_FREE_MASS  (1u << 5)
#define RADIANT_BLE_BCS_FEAT_SOFT_LEAN_MASS (1u << 6)
#define RADIANT_BLE_BCS_FEAT_BODY_WATER     (1u << 7)
#define RADIANT_BLE_BCS_FEAT_IMPEDANCE      (1u << 8)
#define RADIANT_BLE_BCS_FEAT_WEIGHT         (1u << 9)
#define RADIANT_BLE_BCS_FEAT_HEIGHT         (1u << 10)
#define RADIANT_BLE_BCS_FEAT_WEIGHT_RES_SHIFT 11u
#define RADIANT_BLE_BCS_FEAT_HEIGHT_RES_SHIFT 15u

struct radiant_ble_bcs_meas {
	uint16_t flags;           /* as on the air */
	uint16_t body_fat_deci;   /* 0.1 %, or RADIANT_BLE_BCS_FAT_UNSUCCESSFUL */
	struct radiant_ble_wss_time time;
	uint8_t user_id;
	uint16_t basal_metab_kj;
	uint16_t muscle_pct_deci;
	uint16_t muscle_mass;     /* mass unit: 0.005 kg / 0.01 lb */
	uint16_t fat_free_mass;
	uint16_t soft_lean_mass;
	uint16_t body_water_mass;
	uint16_t impedance_deci;  /* 0.1 ohm */
	uint16_t weight;
	uint16_t height;          /* 0.001 m / 0.1 in */
};

/* The length the flags select, or -EINVAL for a reserved bit. */
int radiant_ble_bcs_len(uint16_t flags);

/* Encode one record. Length, -EINVAL (NULL, reserved bit) or -ENOMEM. */
int radiant_ble_bcs_encode(const struct radiant_ble_bcs_meas *m, uint8_t *buf, size_t cap);

/* The Body Composition Feature value: `bits` (RADIANT_BLE_BCS_FEAT_* 0..10)
 * plus the resolution codes (WSS's coding), masked to their fields. */
uint32_t radiant_ble_bcs_feature(uint32_t bits, uint8_t weight_res_code,
				 uint8_t height_res_code);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_BLE_BCS_H_ */
