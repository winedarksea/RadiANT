/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_decode.h - decoders for the SIG fitness measurement
 * characteristics a receiver (a watch, a head unit, a dual ANT+/BLE bridge)
 * gets as notifications (CONFIG_RADIANT_BLE_DECODE):
 *
 *   0x2A37 Heart Rate Measurement          (HRS 1.0)
 *   0x2A63 Cycling Power Measurement       (CPS 1.1)
 *   0x2A5B CSC Measurement                 (CSCS 1.0)
 *   0x2A53 RSC Measurement                 (RSCS 1.0)
 *   0x2AD2 Indoor Bike Data                (GSS 3.127)
 *   0x2ACD Treadmill Data                  (GSS 3.241)
 *   0x2ACE Cross Trainer Data              (GSS cross_trainer_data)
 *   0x2ACF Step Climber Data               (GSS step_climber_data)
 *   0x2AD0 Stair Climber Data              (GSS stair_climber_data)
 *   0x2AD1 Rower Data                      (GSS rower_data)
 *
 * FTMS field types are the GATT Specification Supplement's (2025-01-15),
 * which FTMS 1.0.1 defers to, with ONE exception: Indoor Bike Resistance
 * Level is read as sint16, resolution 1, per FTMS 1.0 and deployed devices
 * (trainers and apps in the field, and apps/smart_trainer, send it so); GSS
 * 2025 lists uint8 x10. A one-byte parse of a two-byte field shifts every
 * later field (power, energy, elapsed time), so the decoder follows what is
 * on the air (owner decision 2026-12-09). Treadmill Pace is the GSS's uint16
 * seconds per 500 m (FTMS 1.0: uint8 0.1 km/min).
 *
 * Rower and Cross Trainer Resistance Level get the same exception, for the
 * same reason: sint16 in the SIG's characteristic files of FTMS 1.0 (2017)
 * and in the open-source receivers that work with deployed machines, uint8
 * x10 in the GSS. The two differ in resolution: 1 for the rower, 0.1 for the
 * cross trainer.
 *
 * BOTH WIDTHS. When the chosen width runs short and the packet ends exactly
 * where the narrow width (GSS uint8 x10 resistance, FTMS 1.0 uint8 pace)
 * would end it, the narrow reading is kept, scaled to the same units, and
 * resistance_narrow / pace_narrow is set. Any other length is -EMSGSIZE.
 *
 * A SPLIT RECORD (FTMS 4.19) arrives as several notifications, and each one
 * decodes on its own: more_data is set on all but the last. Joining them is
 * the caller's job.
 *
 * PURE. No kernel, no Bluetooth host: bytes in, a struct out. They build on
 * stock Zephyr and on a host with no Bluetooth at all, and radiant/tests/
 * ble_decode compiles them unmodified on native_sim.
 *
 * FOREIGN INPUT. The bytes come from any device in range, so every decoder:
 *
 *   - checks every field against `len` before reading it. A field the flags
 *     declare that the bytes do not hold is -EMSGSIZE, never an over-read;
 *   - ignores RFU flag bits (the specs' "reserved for future use": a newer
 *     revision appends the fields of a new bit after the known ones, so the
 *     known fields still parse) and any bytes after the declared fields;
 *   - zeroes *out first, so on any error every has_* flag is false;
 *   - leaves values in the characteristic's own units (the comment on each
 *     field names them). Turning them into samples is the caller's job.
 *
 * On success each returns the number of bytes the declared fields occupy
 * (<= len; trailing bytes are not counted). Errors: -EINVAL for a NULL
 * buffer or out; -EMSGSIZE for input shorter than its flags declare.
 *
 * Every optional field has a has_* flag. A value is meaningful only when its
 * flag is true. Bits that are flags in their own right rather than gates for
 * a field (CPS balance reference, torque source, offset compensation; RSC
 * running; HRS contact) are reported as bools whatever else is present;
 * `flags` keeps the raw word for anything else.
 */
#ifndef RADIANT_BLE_DECODE_H_
#define RADIANT_BLE_DECODE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The characteristic UUIDs the decoders serve. */
#define RADIANT_BLE_UUID16_HEART_RATE_MEAS   0x2A37u
#define RADIANT_BLE_UUID16_CYCLING_POWER_MEAS 0x2A63u
#define RADIANT_BLE_UUID16_CSC_MEAS          0x2A5Bu
#define RADIANT_BLE_UUID16_RSC_MEAS          0x2A53u
#define RADIANT_BLE_UUID16_INDOOR_BIKE_DATA  0x2AD2u
#define RADIANT_BLE_UUID16_TREADMILL_DATA    0x2ACDu
#define RADIANT_BLE_UUID16_CROSS_TRAINER_DATA 0x2ACEu
#define RADIANT_BLE_UUID16_STEP_CLIMBER_DATA 0x2ACFu
#define RADIANT_BLE_UUID16_STAIR_CLIMBER_DATA 0x2AD0u
#define RADIANT_BLE_UUID16_ROWER_DATA        0x2AD1u

/* ── Heart Rate Measurement (0x2A37, HRS 1.0 3.1.1) ──────────────────────── */

/* Flag bits (uint8); bits 5..7 RFU. */
#define RADIANT_BLE_DEC_HRS_UINT16        0x01u /* rate is uint16 */
#define RADIANT_BLE_DEC_HRS_CONTACT       0x02u /* contact detected */
#define RADIANT_BLE_DEC_HRS_CONTACT_SUPP  0x04u /* contact supported */
#define RADIANT_BLE_DEC_HRS_ENERGY        0x08u /* Energy Expended present */
#define RADIANT_BLE_DEC_HRS_RR            0x10u /* RR-Intervals present */

struct radiant_ble_dec_hrs {
	uint8_t flags;
	/* Beats per minute, from the uint8 or the uint16 form. */
	uint16_t bpm;
	/* True when the sensor sent the uint16 form. */
	bool bpm_uint16;
	/* Status bits 2:1. Detected is reported only when supported: HRS
	 * 1.0 gives 0b01 the same meaning as 0b00 (not supported). */
	bool contact_supported;
	bool contact_detected;
	/* Energy Expended, uint16 kJ, cumulative since the last reset (a
	 * sensor holds it at 0xFFFF on overflow). */
	bool has_energy;
	uint16_t energy_kj;
	/* RR-Intervals, uint16 in 1/1024 s, oldest first. They are not
	 * copied: rr_raw points into the decoded buffer (rr_count little-
	 * endian pairs) and is valid as long as that buffer is. Read one with
	 * radiant_ble_dec_hrs_rr(). Every interval that fits a notification
	 * is reported; the flag set with no whole interval is -EMSGSIZE, as
	 * is an odd trailing byte (a truncated interval). */
	bool has_rr;
	size_t rr_count;
	const uint8_t *rr_raw;
};

int radiant_ble_decode_hrs(const uint8_t *buf, size_t len,
			   struct radiant_ble_dec_hrs *out);

/* Interval i (0 = oldest) of a decoded measurement, in 1/1024 s; 0 when i is
 * out of range. */
uint16_t radiant_ble_dec_hrs_rr(const struct radiant_ble_dec_hrs *m, size_t i);

/* ── Cycling Power Measurement (0x2A63, CPS 1.1 3.2) ─────────────────────── */

/* Flag bits (uint16); bits 13..15 RFU. */
#define RADIANT_BLE_DEC_CPS_BALANCE          (1u << 0)
#define RADIANT_BLE_DEC_CPS_BALANCE_REF_LEFT (1u << 1)
#define RADIANT_BLE_DEC_CPS_ACC_TORQUE       (1u << 2)
#define RADIANT_BLE_DEC_CPS_TORQUE_CRANK     (1u << 3)
#define RADIANT_BLE_DEC_CPS_WHEEL            (1u << 4)
#define RADIANT_BLE_DEC_CPS_CRANK            (1u << 5)
#define RADIANT_BLE_DEC_CPS_EXTREME_FORCE    (1u << 6)
#define RADIANT_BLE_DEC_CPS_EXTREME_TORQUE   (1u << 7)
#define RADIANT_BLE_DEC_CPS_EXTREME_ANGLES   (1u << 8)
#define RADIANT_BLE_DEC_CPS_TOP_DEAD_SPOT    (1u << 9)
#define RADIANT_BLE_DEC_CPS_BOTTOM_DEAD_SPOT (1u << 10)
#define RADIANT_BLE_DEC_CPS_ACC_ENERGY       (1u << 11)
#define RADIANT_BLE_DEC_CPS_OFFSET_COMP      (1u << 12)

struct radiant_ble_dec_cps {
	uint16_t flags;
	/* Instantaneous Power, sint16 W (mandatory). */
	int16_t power_w;
	/* Pedal Power Balance, uint8 in 1/2 %. balance_ref_left is flag bit 1:
	 * true = the percentage is the left pedal's, false = unknown. */
	bool has_balance;
	uint8_t balance_half_pct;
	bool balance_ref_left;
	/* Accumulated Torque, uint16 in 1/32 Nm. torque_crank_based is flag
	 * bit 3: true = crank based, false = wheel based. */
	bool has_acc_torque;
	uint16_t acc_torque_32nds_nm;
	bool torque_crank_based;
	/* Cumulative Wheel Revolutions uint32, Last Wheel Event Time uint16 in
	 * 1/2048 s (CSC uses 1/1024 s; CPS does not). */
	bool has_wheel;
	uint32_t wheel_revs;
	uint16_t wheel_event_2048ths;
	/* Cumulative Crank Revolutions uint16, Last Crank Event Time uint16 in
	 * 1/1024 s. */
	bool has_crank;
	uint16_t crank_revs;
	uint16_t crank_event_1024ths;
	/* Maximum and Minimum Force Magnitude, sint16 N. */
	bool has_extreme_force;
	int16_t force_max_n;
	int16_t force_min_n;
	/* Maximum and Minimum Torque Magnitude, sint16 in 1/32 Nm. CPS lets a
	 * sensor send forces or torques, not both; both are decoded if both
	 * flags are set, since the layout is still determined. */
	bool has_extreme_torque;
	int16_t torque_max_32nds_nm;
	int16_t torque_min_32nds_nm;
	/* Maximum and Minimum Angle, uint12 degrees each, packed in 3 bytes:
	 * the maximum in the low 12 bits. */
	bool has_extreme_angles;
	uint16_t angle_max_deg;
	uint16_t angle_min_deg;
	/* Top and Bottom Dead Spot Angle, uint16 degrees. */
	bool has_top_dead_spot;
	uint16_t top_dead_spot_deg;
	bool has_bottom_dead_spot;
	uint16_t bottom_dead_spot_deg;
	/* Accumulated Energy, uint16 kJ. */
	bool has_acc_energy;
	uint16_t acc_energy_kj;
	/* Offset Compensation Indicator, flag bit 12 (no field). */
	bool offset_compensation;
};

int radiant_ble_decode_cps(const uint8_t *buf, size_t len,
			   struct radiant_ble_dec_cps *out);

/* ── CSC Measurement (0x2A5B, CSCS 1.0 3.1) ──────────────────────────────── */

/* Flag bits (uint8); bits 2..7 RFU. */
#define RADIANT_BLE_DEC_CSC_WHEEL (1u << 0)
#define RADIANT_BLE_DEC_CSC_CRANK (1u << 1)

struct radiant_ble_dec_csc {
	uint8_t flags;
	/* Cumulative Wheel Revolutions uint32, Last Wheel Event Time uint16 in
	 * 1/1024 s. */
	bool has_wheel;
	uint32_t wheel_revs;
	uint16_t wheel_event_1024ths;
	/* Cumulative Crank Revolutions uint16, Last Crank Event Time uint16 in
	 * 1/1024 s. */
	bool has_crank;
	uint16_t crank_revs;
	uint16_t crank_event_1024ths;
};

int radiant_ble_decode_csc(const uint8_t *buf, size_t len,
			   struct radiant_ble_dec_csc *out);

/* ── RSC Measurement (0x2A53, RSCS 1.0 3.1) ──────────────────────────────── */

/* Flag bits (uint8); bits 3..7 RFU. */
#define RADIANT_BLE_DEC_RSC_STRIDE   (1u << 0)
#define RADIANT_BLE_DEC_RSC_DISTANCE (1u << 1)
#define RADIANT_BLE_DEC_RSC_RUNNING  (1u << 2)

struct radiant_ble_dec_rsc {
	uint8_t flags;
	/* Instantaneous Speed, uint16 in 1/256 m/s (mandatory). */
	uint16_t speed_256ths_mps;
	/* Instantaneous Cadence, uint8 steps per minute (mandatory). */
	uint8_t cadence_spm;
	/* Instantaneous Stride Length, uint16 in 1/100 m. */
	bool has_stride;
	uint16_t stride_cm;
	/* Total Distance, uint32 in 1/10 m. */
	bool has_distance;
	uint32_t distance_dm;
	/* Walking or Running Status, flag bit 2: true = running. */
	bool running;
};

int radiant_ble_decode_rsc(const uint8_t *buf, size_t len,
			   struct radiant_ble_dec_rsc *out);

/* ── FTMS shared pieces ──────────────────────────────────────────────────── */

/* Expended Energy, one flag for three fields (all six records):
 * Total Energy uint16 kcal, Energy Per Hour uint16 kcal, Energy Per Minute
 * uint8 kcal. FTMS has the server send 0xFFFF / 0xFF for a sub-field it does
 * not support; they are passed through as is. */
struct radiant_ble_dec_ftms_energy {
	uint16_t total_kcal;
	uint16_t per_hour_kcal;
	uint8_t per_minute_kcal;
};

/* ── Indoor Bike Data (0x2AD2, GSS 3.127) ───────────────────────────────── */

/* Flag bits (uint16); bits 13..15 RFU. Bit 0 is INVERTED: clear means
 * Instantaneous Speed is present; set ("More Data") means it is absent and
 * the record continues in another notification (FTMS 4.19). */
#define RADIANT_BLE_DEC_IBD_MORE_DATA     (1u << 0)
#define RADIANT_BLE_DEC_IBD_AVG_SPEED     (1u << 1)
#define RADIANT_BLE_DEC_IBD_CADENCE       (1u << 2)
#define RADIANT_BLE_DEC_IBD_AVG_CADENCE   (1u << 3)
#define RADIANT_BLE_DEC_IBD_DISTANCE      (1u << 4)
#define RADIANT_BLE_DEC_IBD_RESISTANCE    (1u << 5)
#define RADIANT_BLE_DEC_IBD_POWER         (1u << 6)
#define RADIANT_BLE_DEC_IBD_AVG_POWER     (1u << 7)
#define RADIANT_BLE_DEC_IBD_ENERGY        (1u << 8)
#define RADIANT_BLE_DEC_IBD_HEART_RATE    (1u << 9)
#define RADIANT_BLE_DEC_IBD_MET           (1u << 10)
#define RADIANT_BLE_DEC_IBD_ELAPSED       (1u << 11)
#define RADIANT_BLE_DEC_IBD_REMAINING     (1u << 12)

struct radiant_ble_dec_ftms_bike {
	uint16_t flags;
	/* Flag bit 0 as sent; has_speed is its inverse. */
	bool more_data;
	/* Instantaneous / Average Speed, uint16 in 0.01 km/h. */
	bool has_speed;
	uint16_t speed_centi_kph;
	bool has_avg_speed;
	uint16_t avg_speed_centi_kph;
	/* Instantaneous / Average Cadence, uint16 in 0.5 rpm. */
	bool has_cadence;
	uint16_t cadence_half_rpm;
	bool has_avg_cadence;
	uint16_t avg_cadence_half_rpm;
	/* Total Distance, uint24 m. */
	bool has_distance;
	uint32_t distance_m;
	/* Resistance Level, sint16, unitless, resolution 1, per FTMS 1.0 and
	 * deployed devices. (GSS 2025 3.127 lists uint8 with d = 1; see the
	 * header comment.) */
	bool has_resistance;
	int16_t resistance;
	/* The packet carried GSS 2025's uint8 x10; resistance is that x10. */
	bool resistance_narrow;
	/* Instantaneous / Average Power, sint16 W. */
	bool has_power;
	int16_t power_w;
	bool has_avg_power;
	int16_t avg_power_w;
	bool has_energy;
	struct radiant_ble_dec_ftms_energy energy;
	/* Heart Rate, uint8 bpm. */
	bool has_heart_rate;
	uint8_t heart_rate_bpm;
	/* Metabolic Equivalent, uint8 in 0.1 MET. */
	bool has_met;
	uint8_t met_tenths;
	/* Elapsed / Remaining Time, uint16 s. */
	bool has_elapsed;
	uint16_t elapsed_s;
	bool has_remaining;
	uint16_t remaining_s;
};

int radiant_ble_decode_ftms_bike(const uint8_t *buf, size_t len,
				 struct radiant_ble_dec_ftms_bike *out);

/* ── Treadmill Data (0x2ACD, GSS 3.241) ─────────────────────────────────── */

/* Flag bits (uint16); bits 13..15 RFU. Bit 0 is INVERTED as in Indoor Bike
 * Data. Bit 3 gates Inclination AND Ramp Angle Setting, bit 4 the Positive
 * AND Negative Elevation Gain, bit 7 the three Expended Energy fields, bit 12
 * Force on Belt AND Power Output. */
#define RADIANT_BLE_DEC_TMD_MORE_DATA     (1u << 0)
#define RADIANT_BLE_DEC_TMD_AVG_SPEED     (1u << 1)
#define RADIANT_BLE_DEC_TMD_DISTANCE      (1u << 2)
#define RADIANT_BLE_DEC_TMD_INCLINATION   (1u << 3)
#define RADIANT_BLE_DEC_TMD_ELEVATION     (1u << 4)
#define RADIANT_BLE_DEC_TMD_PACE          (1u << 5)
#define RADIANT_BLE_DEC_TMD_AVG_PACE      (1u << 6)
#define RADIANT_BLE_DEC_TMD_ENERGY        (1u << 7)
#define RADIANT_BLE_DEC_TMD_HEART_RATE    (1u << 8)
#define RADIANT_BLE_DEC_TMD_MET           (1u << 9)
#define RADIANT_BLE_DEC_TMD_ELAPSED       (1u << 10)
#define RADIANT_BLE_DEC_TMD_REMAINING     (1u << 11)
#define RADIANT_BLE_DEC_TMD_FORCE_POWER   (1u << 12)

struct radiant_ble_dec_ftms_treadmill {
	uint16_t flags;
	bool more_data;
	/* Instantaneous / Average Speed, uint16 in 0.01 km/h. */
	bool has_speed;
	uint16_t speed_centi_kph;
	bool has_avg_speed;
	uint16_t avg_speed_centi_kph;
	/* Total Distance, uint24 m. */
	bool has_distance;
	uint32_t distance_m;
	/* Inclination sint16 in 0.1 %, Ramp Angle Setting sint16 in 0.1
	 * degree. FTMS sends 0x7FFF for one the machine does not support. */
	bool has_inclination;
	int16_t inclination_tenth_pct;
	int16_t ramp_angle_tenth_deg;
	/* Positive / Negative Elevation Gain, uint16 in 0.1 m. */
	bool has_elevation;
	uint16_t pos_elevation_dm;
	uint16_t neg_elevation_dm;
	/* Instantaneous / Average Pace, uint16 seconds per 500 m (GSS
	 * 3.241). */
	bool has_pace;
	uint16_t pace_s_per_500m;
	bool has_avg_pace;
	uint16_t avg_pace_s_per_500m;
	/* The packet carried FTMS 1.0's uint8 0.1 km/min, converted to s per
	 * 500 m (300 / value, rounded; 0 = stopped). */
	bool pace_narrow;
	bool has_energy;
	struct radiant_ble_dec_ftms_energy energy;
	/* Heart Rate, uint8 bpm. */
	bool has_heart_rate;
	uint8_t heart_rate_bpm;
	/* Metabolic Equivalent, uint8 in 0.1 MET (FTMS 1.0 and Indoor Bike
	 * Data; GSS 3.241 states no resolution for the treadmill's). */
	bool has_met;
	uint8_t met_tenths;
	/* Elapsed / Remaining Time, uint16 s. */
	bool has_elapsed;
	uint16_t elapsed_s;
	bool has_remaining;
	uint16_t remaining_s;
	/* Force on Belt sint16 N, Power Output sint16 W. */
	bool has_force_power;
	int16_t force_on_belt_n;
	int16_t power_w;
};

int radiant_ble_decode_ftms_treadmill(const uint8_t *buf, size_t len,
				      struct radiant_ble_dec_ftms_treadmill *out);

/* ── Cross Trainer Data (0x2ACE) ────────────────────────────────────────── */

/* Flag bits. The Flags field is 24 BITS, 3 bytes, unlike the other five
 * records; bits 16..23 RFU. Bit 0 is INVERTED: clear means Instantaneous Speed
 * is present. Bit 3 gates the step rate AND its average, bit 5 both elevation
 * gains, bit 6 Inclination AND Ramp Angle Setting. Bit 15 is the movement
 * direction and gates no field. */
#define RADIANT_BLE_DEC_CTD_MORE_DATA     (1u << 0)
#define RADIANT_BLE_DEC_CTD_AVG_SPEED     (1u << 1)
#define RADIANT_BLE_DEC_CTD_DISTANCE      (1u << 2)
#define RADIANT_BLE_DEC_CTD_STEP_RATE     (1u << 3)
#define RADIANT_BLE_DEC_CTD_STRIDES       (1u << 4)
#define RADIANT_BLE_DEC_CTD_ELEVATION     (1u << 5)
#define RADIANT_BLE_DEC_CTD_INCLINATION   (1u << 6)
#define RADIANT_BLE_DEC_CTD_RESISTANCE    (1u << 7)
#define RADIANT_BLE_DEC_CTD_POWER         (1u << 8)
#define RADIANT_BLE_DEC_CTD_AVG_POWER     (1u << 9)
#define RADIANT_BLE_DEC_CTD_ENERGY        (1u << 10)
#define RADIANT_BLE_DEC_CTD_HEART_RATE    (1u << 11)
#define RADIANT_BLE_DEC_CTD_MET           (1u << 12)
#define RADIANT_BLE_DEC_CTD_ELAPSED       (1u << 13)
#define RADIANT_BLE_DEC_CTD_REMAINING     (1u << 14)
#define RADIANT_BLE_DEC_CTD_BACKWARD      (1u << 15)

struct radiant_ble_dec_ftms_cross_trainer {
	uint32_t flags;
	bool more_data;
	/* Movement Direction, flag bit 15: true = backward. */
	bool backward;
	/* Instantaneous / Average Speed, uint16 in 0.01 km/h. */
	bool has_speed;
	uint16_t speed_centi_kph;
	bool has_avg_speed;
	uint16_t avg_speed_centi_kph;
	/* Total Distance, uint24 m. */
	bool has_distance;
	uint32_t distance_m;
	/* Steps Per Minute and Average Step Rate, uint16. FTMS sends 0xFFFF
	 * for one the machine does not support. */
	bool has_step_rate;
	uint16_t step_rate_spm;
	uint16_t avg_step_rate_spm;
	/* Stride Count, uint16 in 0.1 stride (a stride is two steps). */
	bool has_strides;
	uint16_t stride_tenths;
	/* Positive / Negative Elevation Gain, uint16 in WHOLE metres (Treadmill
	 * Data: 0.1 m). */
	bool has_elevation;
	uint16_t pos_elevation_m;
	uint16_t neg_elevation_m;
	/* Inclination sint16 in 0.1 %, Ramp Angle Setting sint16 in 0.1
	 * degree. FTMS sends 0x7FFF for one the machine does not support. */
	bool has_inclination;
	int16_t inclination_tenth_pct;
	int16_t ramp_angle_tenth_deg;
	/* Resistance Level, sint16 in 0.1 as sent (see the header comment).
	 * Some deployed machines send whole levels here instead; the record
	 * does not say which. */
	bool has_resistance;
	int16_t resistance_tenths;
	/* The packet carried the GSS's uint8 x10, converted to tenths. */
	bool resistance_narrow;
	/* Instantaneous / Average Power, sint16 W. */
	bool has_power;
	int16_t power_w;
	bool has_avg_power;
	int16_t avg_power_w;
	bool has_energy;
	struct radiant_ble_dec_ftms_energy energy;
	/* Heart Rate, uint8 bpm. */
	bool has_heart_rate;
	uint8_t heart_rate_bpm;
	/* Metabolic Equivalent, uint8 in 0.1 MET. */
	bool has_met;
	uint8_t met_tenths;
	/* Elapsed / Remaining Time, uint16 s. */
	bool has_elapsed;
	uint16_t elapsed_s;
	bool has_remaining;
	uint16_t remaining_s;
};

int radiant_ble_decode_ftms_cross_trainer(const uint8_t *buf, size_t len,
					  struct radiant_ble_dec_ftms_cross_trainer *out);

/* ── Step Climber Data (0x2ACF) ─────────────────────────────────────────── */

/* Flag bits (uint16); bits 9..15 RFU. Bit 0 is INVERTED: clear means Floors
 * AND Step Count are present. */
#define RADIANT_BLE_DEC_STEP_MORE_DATA    (1u << 0)
#define RADIANT_BLE_DEC_STEP_STEP_RATE    (1u << 1)
#define RADIANT_BLE_DEC_STEP_AVG_RATE     (1u << 2)
#define RADIANT_BLE_DEC_STEP_ELEVATION    (1u << 3)
#define RADIANT_BLE_DEC_STEP_ENERGY       (1u << 4)
#define RADIANT_BLE_DEC_STEP_HEART_RATE   (1u << 5)
#define RADIANT_BLE_DEC_STEP_MET          (1u << 6)
#define RADIANT_BLE_DEC_STEP_ELAPSED      (1u << 7)
#define RADIANT_BLE_DEC_STEP_REMAINING    (1u << 8)

struct radiant_ble_dec_ftms_step_climber {
	uint16_t flags;
	bool more_data;
	/* Floors and Step Count, uint16 each: one flag, both or neither. */
	bool has_floors;
	uint16_t floors;
	uint16_t step_count;
	/* Steps Per Minute / Average Step Rate, uint16. */
	bool has_step_rate;
	uint16_t step_rate_spm;
	bool has_avg_step_rate;
	uint16_t avg_step_rate_spm;
	/* Positive Elevation Gain, uint16 in whole metres. */
	bool has_elevation;
	uint16_t pos_elevation_m;
	bool has_energy;
	struct radiant_ble_dec_ftms_energy energy;
	/* Heart Rate, uint8 bpm. */
	bool has_heart_rate;
	uint8_t heart_rate_bpm;
	/* Metabolic Equivalent, uint8 in 0.1 MET. */
	bool has_met;
	uint8_t met_tenths;
	/* Elapsed / Remaining Time, uint16 s. */
	bool has_elapsed;
	uint16_t elapsed_s;
	bool has_remaining;
	uint16_t remaining_s;
};

int radiant_ble_decode_ftms_step_climber(const uint8_t *buf, size_t len,
					 struct radiant_ble_dec_ftms_step_climber *out);

/* ── Stair Climber Data (0x2AD0) ────────────────────────────────────────── */

/* Flag bits (uint16); bits 10..15 RFU. Bit 0 is INVERTED: clear means Floors
 * is present. No Step Count, and a Stride Count at bit 4, so every later bit
 * is one higher than in Step Climber Data. */
#define RADIANT_BLE_DEC_STAIR_MORE_DATA   (1u << 0)
#define RADIANT_BLE_DEC_STAIR_STEP_RATE   (1u << 1)
#define RADIANT_BLE_DEC_STAIR_AVG_RATE    (1u << 2)
#define RADIANT_BLE_DEC_STAIR_ELEVATION   (1u << 3)
#define RADIANT_BLE_DEC_STAIR_STRIDES     (1u << 4)
#define RADIANT_BLE_DEC_STAIR_ENERGY      (1u << 5)
#define RADIANT_BLE_DEC_STAIR_HEART_RATE  (1u << 6)
#define RADIANT_BLE_DEC_STAIR_MET         (1u << 7)
#define RADIANT_BLE_DEC_STAIR_ELAPSED     (1u << 8)
#define RADIANT_BLE_DEC_STAIR_REMAINING   (1u << 9)

struct radiant_ble_dec_ftms_stair_climber {
	uint16_t flags;
	bool more_data;
	/* Floors, uint16. */
	bool has_floors;
	uint16_t floors;
	/* Steps Per Minute / Average Step Rate, uint16. */
	bool has_step_rate;
	uint16_t step_rate_spm;
	bool has_avg_step_rate;
	uint16_t avg_step_rate_spm;
	/* Positive Elevation Gain, uint16 in whole metres. */
	bool has_elevation;
	uint16_t pos_elevation_m;
	/* Stride Count, uint16 in WHOLE strides (Cross Trainer Data: 0.1). */
	bool has_strides;
	uint16_t stride_count;
	bool has_energy;
	struct radiant_ble_dec_ftms_energy energy;
	/* Heart Rate, uint8 bpm. */
	bool has_heart_rate;
	uint8_t heart_rate_bpm;
	/* Metabolic Equivalent, uint8 in 0.1 MET. */
	bool has_met;
	uint8_t met_tenths;
	/* Elapsed / Remaining Time, uint16 s. */
	bool has_elapsed;
	uint16_t elapsed_s;
	bool has_remaining;
	uint16_t remaining_s;
};

int radiant_ble_decode_ftms_stair_climber(const uint8_t *buf, size_t len,
					  struct radiant_ble_dec_ftms_stair_climber *out);

/* ── Rower Data (0x2AD1) ────────────────────────────────────────────────── */

/* Flag bits (uint16); bits 13..15 RFU. Bit 0 is INVERTED: clear means Stroke
 * Rate AND Stroke Count are present. */
#define RADIANT_BLE_DEC_RWD_MORE_DATA     (1u << 0)
#define RADIANT_BLE_DEC_RWD_AVG_RATE      (1u << 1)
#define RADIANT_BLE_DEC_RWD_DISTANCE      (1u << 2)
#define RADIANT_BLE_DEC_RWD_PACE          (1u << 3)
#define RADIANT_BLE_DEC_RWD_AVG_PACE      (1u << 4)
#define RADIANT_BLE_DEC_RWD_POWER         (1u << 5)
#define RADIANT_BLE_DEC_RWD_AVG_POWER     (1u << 6)
#define RADIANT_BLE_DEC_RWD_RESISTANCE    (1u << 7)
#define RADIANT_BLE_DEC_RWD_ENERGY        (1u << 8)
#define RADIANT_BLE_DEC_RWD_HEART_RATE    (1u << 9)
#define RADIANT_BLE_DEC_RWD_MET           (1u << 10)
#define RADIANT_BLE_DEC_RWD_ELAPSED       (1u << 11)
#define RADIANT_BLE_DEC_RWD_REMAINING     (1u << 12)

struct radiant_ble_dec_ftms_rower {
	uint16_t flags;
	bool more_data;
	/* Stroke Rate, uint8 in HALF strokes per minute, and Stroke Count,
	 * uint16: one flag, both or neither. Some deployed rowers send whole
	 * strokes per minute instead; the record does not say so. */
	bool has_stroke;
	uint8_t stroke_rate_half_spm;
	uint16_t stroke_count;
	/* Average Stroke Rate, uint8 in half strokes per minute. */
	bool has_avg_stroke_rate;
	uint8_t avg_stroke_rate_half_spm;
	/* Total Distance, uint24 m. */
	bool has_distance;
	uint32_t distance_m;
	/* Instantaneous / Average Pace, uint16 seconds per 500 m. Machines send
	 * 0 or 0xFFFF when nobody rows. */
	bool has_pace;
	uint16_t pace_s_per_500m;
	bool has_avg_pace;
	uint16_t avg_pace_s_per_500m;
	/* Instantaneous / Average Power, sint16 W. */
	bool has_power;
	int16_t power_w;
	bool has_avg_power;
	int16_t avg_power_w;
	/* Resistance Level, sint16, resolution 1 (see the header comment). */
	bool has_resistance;
	int16_t resistance;
	/* The packet carried the GSS's uint8 x10; resistance is that x10. */
	bool resistance_narrow;
	bool has_energy;
	struct radiant_ble_dec_ftms_energy energy;
	/* Heart Rate, uint8 bpm. */
	bool has_heart_rate;
	uint8_t heart_rate_bpm;
	/* Metabolic Equivalent, uint8 in 0.1 MET. */
	bool has_met;
	uint8_t met_tenths;
	/* Elapsed / Remaining Time, uint16 s. */
	bool has_elapsed;
	uint16_t elapsed_s;
	bool has_remaining;
	uint16_t remaining_s;
};

int radiant_ble_decode_ftms_rower(const uint8_t *buf, size_t len,
				  struct radiant_ble_dec_ftms_rower *out);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_BLE_DECODE_H_ */
