/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_ftms_data.h - the Fitness Machine Service data records, as pure
 * encoders: Treadmill Data (0x2ACD) and Indoor Bike Data (0x2AD2), FTMS 1.0's
 * "Treadmill Data" and "Indoor Bike Data" characteristic sections.
 *
 * WHY HERE. apps/treadmill (treadmill_ftms_data.c) and apps/smart_trainer
 * (trainer_equip.c) each wrote their record by hand. The byte layout is the
 * specification's, not the machine's, so it lives once in the module; the
 * applications keep what is theirs - which fields they have, the unit
 * conversions from their own state, and the FTMS Reset baseline - and call
 * these encoders with values already in the record's units. A receiver
 * (Phase 6's decoders) parses the same struct.
 *
 * THE STRUCT IS THE RECORD. `flags` is the record's Flags field exactly as it
 * goes on the air, and each value is in the record's own unit and width
 * (uint24 Total Distance is a uint32 whose low 24 bits are sent). The encoder
 * writes the fields the flags select, in the record's order, and nothing else.
 * It does not saturate or convert: a caller that wants a ceiling applies it.
 *
 * Traps the flags carry (both records):
 *   - bit 0 "More Data" is INVERTED: CLEAR means Instantaneous Speed is
 *     present. (Set only on the non-final parts of a record split across
 *     notifications, which carry no speed.)
 *   - one flag can cover several fields: Expended Energy is Total Energy
 *     (uint16 kcal), Energy Per Hour (uint16 kcal) AND Energy Per Minute
 *     (uint8 kcal); Treadmill bit 3 is Inclination AND Ramp Angle Setting;
 *     bit 4 is the Positive AND Negative Elevation Gain pair; bit 12 is
 *     Force On Belt AND Power Output.
 *   - bits 13..15 are reserved in both records: -EINVAL.
 *
 * FIELD WIDTHS follow the GATT Specification Supplement (2025-01-15, 3.241
 * Treadmill Data, 3.127 Indoor Bike Data), with ONE exception: Indoor Bike
 * Data's Resistance Level is sint16, resolution 1, per FTMS 1.0 and deployed
 * devices (trainers and apps in the field, and apps/smart_trainer); GSS 2025
 * lists uint8 x10. radiant_ble_decode reads it the same way. Treadmill
 * Data's pace fields are the GSS's uint16 (s per 500 m; FTMS 1.0's tables
 * had uint8 0.1 km/min); no application sets them.
 *
 * SPLITTING. A record with every field (36 / 30 bytes) exceeds the 20-byte
 * payload of a default 23-byte ATT_MTU; FTMS 1.0 then splits it across
 * notifications with More Data. The encoder does not split: it returns
 * -ENOMEM when `cap` cannot hold what the flags select, and a caller whose
 * record may be long sends the parts itself (radiant_ble_ftms_machine's
 * encode_data_part). The smart trainer's record fits 20 bytes; the
 * treadmill's does not once it carries Expended Energy, and
 * apps/treadmill/src/treadmill_ftms_data.c splits it.
 *
 * Kernel-free (radiant_ble_ftms_data.c): compiled into an image with
 * CONFIG_RADIANT_BLE_FTMS and, unmodified, by radiant/tests/ftms,
 * apps/treadmill/tests/pages and apps/smart_trainer/tests/glue on native_sim.
 */
#ifndef RADIANT_BLE_FTMS_DATA_H_
#define RADIANT_BLE_FTMS_DATA_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* "Data not available" for the sint16 Inclination and Ramp Angle Setting
 * fields. Not in the GSS text; from FTMS 1.0's Treadmill Data field
 * descriptions [recalled, unverified]. apps/treadmill has always sent it. */
#define RADIANT_BLE_FTMS_SINT16_UNKNOWN 0x7FFF

/* ── Treadmill Data (0x2ACD) ────────────────────────────────────────────── */

#define RADIANT_BLE_FTMS_TD_MORE_DATA       (1u << 0)  /* CLEAR: speed present */
#define RADIANT_BLE_FTMS_TD_AVERAGE_SPEED   (1u << 1)
#define RADIANT_BLE_FTMS_TD_TOTAL_DISTANCE  (1u << 2)
#define RADIANT_BLE_FTMS_TD_INCLINATION     (1u << 3)  /* and ramp angle */
#define RADIANT_BLE_FTMS_TD_ELEVATION_GAIN  (1u << 4)  /* positive and negative */
#define RADIANT_BLE_FTMS_TD_INST_PACE       (1u << 5)
#define RADIANT_BLE_FTMS_TD_AVERAGE_PACE    (1u << 6)
#define RADIANT_BLE_FTMS_TD_EXPENDED_ENERGY (1u << 7)  /* total, per hour, per minute */
#define RADIANT_BLE_FTMS_TD_HEART_RATE      (1u << 8)
#define RADIANT_BLE_FTMS_TD_METABOLIC_EQUIV (1u << 9)
#define RADIANT_BLE_FTMS_TD_ELAPSED_TIME    (1u << 10)
#define RADIANT_BLE_FTMS_TD_REMAINING_TIME  (1u << 11)
#define RADIANT_BLE_FTMS_TD_FORCE_POWER     (1u << 12) /* force on belt and power */
#define RADIANT_BLE_FTMS_TD_RESERVED        0xE000u

/* Every field present (More Data clear). */
#define RADIANT_BLE_FTMS_TD_MAX 36u

struct radiant_ble_ftms_treadmill_data {
	uint16_t flags;                /* as on the air */
	uint16_t speed;                /* Instantaneous Speed, 0.01 km/h */
	uint16_t avg_speed;            /* 0.01 km/h */
	uint32_t total_distance_m;     /* uint24, low 24 bits sent */
	int16_t  inclination;          /* 0.1 % */
	int16_t  ramp_angle;           /* 0.1 degree */
	uint16_t pos_elevation;        /* 0.1 m */
	uint16_t neg_elevation;        /* 0.1 m */
	uint16_t inst_pace_s;          /* uint16, s per 500 m (GSS; FTMS 1.0 had uint8) */
	uint16_t avg_pace_s;           /* uint16, s per 500 m */
	uint16_t total_energy_kcal;
	uint16_t energy_per_hour_kcal;
	uint8_t  energy_per_minute_kcal;
	uint8_t  heart_rate_bpm;
	uint8_t  met;                  /* Metabolic Equivalent, 0.1 */
	uint16_t elapsed_s;
	uint16_t remaining_s;
	int16_t  force_on_belt_n;
	int16_t  power_w;
};

/* The encoded length the flags select, or -EINVAL for a reserved bit. */
int radiant_ble_ftms_treadmill_data_len(uint16_t flags);

/* Encode one record into buf[0..cap). Returns the length; -EINVAL for a NULL
 * argument or a reserved flag; -ENOMEM when cap cannot hold it. */
int radiant_ble_ftms_treadmill_data_encode(const struct radiant_ble_ftms_treadmill_data *d,
					   uint8_t *buf, size_t cap);

/* ── Indoor Bike Data (0x2AD2) ──────────────────────────────────────────── */

#define RADIANT_BLE_FTMS_IBD_MORE_DATA       (1u << 0)  /* CLEAR: speed present */
#define RADIANT_BLE_FTMS_IBD_AVERAGE_SPEED   (1u << 1)
#define RADIANT_BLE_FTMS_IBD_INST_CADENCE    (1u << 2)
#define RADIANT_BLE_FTMS_IBD_AVERAGE_CADENCE (1u << 3)
#define RADIANT_BLE_FTMS_IBD_TOTAL_DISTANCE  (1u << 4)
#define RADIANT_BLE_FTMS_IBD_RESISTANCE      (1u << 5)
#define RADIANT_BLE_FTMS_IBD_INST_POWER      (1u << 6)
#define RADIANT_BLE_FTMS_IBD_AVERAGE_POWER   (1u << 7)
#define RADIANT_BLE_FTMS_IBD_EXPENDED_ENERGY (1u << 8)  /* total, per hour, per minute */
#define RADIANT_BLE_FTMS_IBD_HEART_RATE      (1u << 9)
#define RADIANT_BLE_FTMS_IBD_METABOLIC_EQUIV (1u << 10)
#define RADIANT_BLE_FTMS_IBD_ELAPSED_TIME    (1u << 11)
#define RADIANT_BLE_FTMS_IBD_REMAINING_TIME  (1u << 12)
#define RADIANT_BLE_FTMS_IBD_RESERVED        0xE000u

#define RADIANT_BLE_FTMS_IBD_MAX 30u

struct radiant_ble_ftms_indoor_bike_data {
	uint16_t flags;                /* as on the air */
	uint16_t speed;                /* Instantaneous Speed, 0.01 km/h */
	uint16_t avg_speed;            /* 0.01 km/h */
	uint16_t cadence;              /* Instantaneous Cadence, 0.5 /min */
	uint16_t avg_cadence;          /* 0.5 /min */
	uint32_t total_distance_m;     /* uint24, low 24 bits sent */
	/* Resistance Level: sint16, resolution 1, per FTMS 1.0 and deployed
	 * devices; GSS 2025 lists uint8 x10 (see above). */
	int16_t  resistance;
	int16_t  power_w;              /* Instantaneous Power */
	int16_t  avg_power_w;
	uint16_t total_energy_kcal;
	uint16_t energy_per_hour_kcal;
	uint8_t  energy_per_minute_kcal;
	uint8_t  heart_rate_bpm;
	uint8_t  met;                  /* 0.1 */
	uint16_t elapsed_s;
	uint16_t remaining_s;
};

int radiant_ble_ftms_indoor_bike_data_len(uint16_t flags);

int radiant_ble_ftms_indoor_bike_data_encode(const struct radiant_ble_ftms_indoor_bike_data *d,
					     uint8_t *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_BLE_FTMS_DATA_H_ */
