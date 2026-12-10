/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_fec_tx.h - ANT+ Fitness Equipment Control (FE-C), device type 0x11,
 * THE TRANSMIT HALF: the pages a treadmill sends, and the control pages a
 * controller sends it.
 *
 */

#ifndef RADIANT_PROFILE_FEC_TX_H_
#define RADIANT_PROFILE_FEC_TX_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_fec.h>
#include <radiant/radiant_profile_sched.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------------
 * Page numbers this file adds to radiant_profile_fec.h's two
 * ---------------------------------------------------------------------------
 * Decimal names are what the document uses and hex is what goes on the air;
 * both are spelled here because every FE-C conversation mixes them.
 */
#define RADIANT_PROFILE_FEC_PAGE_SETTINGS     0x11u /* page 17, General Settings */
#define RADIANT_PROFILE_FEC_PAGE_METABOLIC    0x12u /* page 18, General FE Metabolic */
#define RADIANT_PROFILE_FEC_PAGE_TREADMILL    0x13u /* page 19, Specific Treadmill Data */
#define RADIANT_PROFILE_FEC_PAGE_CAPABILITIES 0x36u /* page 54, FE Capabilities */
#define RADIANT_PROFILE_FEC_PAGE_CMD_STATUS   0x47u /* page 71, Command Status */

/* The control pages, controller -> equipment, as acknowledged data. */
#define RADIANT_PROFILE_FEC_PAGE_BASIC_RESISTANCE 0x30u /* page 48 */
#define RADIANT_PROFILE_FEC_PAGE_TARGET_POWER     0x31u /* page 49 */
#define RADIANT_PROFILE_FEC_PAGE_WIND_RESISTANCE  0x32u /* page 50 */
#define RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE 0x33u /* page 51 */
#define RADIANT_PROFILE_FEC_PAGE_USER_CONFIG      0x37u /* page 55 */
#define RADIANT_PROFILE_FEC_PAGE_REQUEST          0x46u /* page 70, Request Data Page */

/* ---------------------------------------------------------------------------
 * Grade and incline
 * ---------------------------------------------------------------------------
 */

/* Page 51 bytes 5-6. Grade% = raw x 0.01 - 200.00, so this is the raw value
 * that means 0.00 %. Named rather than spelled 20000 at each use, because
 * 20000 in a diff looks like a plausible number and 0.00 % does not. */
#define RADIANT_PROFILE_FEC_GRADE_ZERO_RAW 20000u
#define RADIANT_PROFILE_FEC_GRADE_INVALID  0xFFFFu

/* The representable span of page 51, in 0.01 % units: raw 0 and raw 40000. */
#define RADIANT_PROFILE_FEC_GRADE_MIN_CENTI_PCT (-20000)
#define RADIANT_PROFILE_FEC_GRADE_MAX_CENTI_PCT (20000)

/* Page 17 bytes 4-5, sint16 in 0.01 %, and NOT the same sentinel as grade's.
 * SS10.1.2.1: +-100.00 % is the stated reporting range. */
#define RADIANT_PROFILE_FEC_INCLINE_INVALID       ((int32_t)0x7FFF)
#define RADIANT_PROFILE_FEC_INCLINE_MIN_CENTI_PCT (-10000)
#define RADIANT_PROFILE_FEC_INCLINE_MAX_CENTI_PCT (10000)

/*
 * Page 51's raw grade -> 0.01 % units. RADIANT_PROFILE_FEC_GRADE_INVALID becomes 0,
 * which is the specified behaviour and not a convenience: SS8.8.4.1 says an
 * FE receiving the invalid value assumes flat ground. Returning an error and
 * leaving the treadmill at its last grade would be the FE deciding to keep
 * climbing because the controller stopped saying anything.
 *
 * Raw values above 40000 (+200.00 %, the top of SS8.8.4.1's span) other than
 * the sentinel clamp to RADIANT_PROFILE_FEC_GRADE_MAX_CENTI_PCT and still
 * report valid: *valid means "not the sentinel", not "in spec".
 *
 * Out-param rather than a return value only so the "was it the sentinel"
 * answer survives; *valid may be NULL when the caller does not care.
 */
int32_t radiant_profile_fec_grade_to_centi_pct(uint16_t raw, bool *valid);

/* The inverse, clamped into the representable span. Used by page 71's echo,
 * which must carry back the grade the controller sent. */
uint16_t radiant_profile_fec_centi_pct_to_grade(int32_t centi_pct);

/* ---------------------------------------------------------------------------
 * Page 54's capability bits - byte 7. Bit 2 is the one that matters here.
 * ---------------------------------------------------------------------------
 */
#define RADIANT_PROFILE_FEC_CAP_BASIC_RESISTANCE (1u << 0)
#define RADIANT_PROFILE_FEC_CAP_TARGET_POWER     (1u << 1)
/* SIMULATION MODE IS WHAT UNLOCKS PAGE 51. A controller reads page 54, sees
 * this bit clear, and never sends a track-resistance command - so an
 * implementation that honours page 51 without declaring this is an
 * implementation nobody will ever exercise. Declaring it without honouring
 * page 51 is the same mistake pointing the other way. */
#define RADIANT_PROFILE_FEC_CAP_SIMULATION       (1u << 2)

/* ---------------------------------------------------------------------------
 * Page 71's command status codes - byte 3
 * ---------------------------------------------------------------------------
 * EVERY acknowledged control page owes one of these, with the sequence number
 * the command carried. A controller that gets no page 71 reports the equipment
 * as broken rather than as ignoring it, which is a worse failure than either.
 */
#define RADIANT_PROFILE_FEC_CMD_STATUS_PASS          0u
#define RADIANT_PROFILE_FEC_CMD_STATUS_FAIL          1u
#define RADIANT_PROFILE_FEC_CMD_STATUS_NOT_SUPPORTED 2u
#define RADIANT_PROFILE_FEC_CMD_STATUS_REJECTED      3u
#define RADIANT_PROFILE_FEC_CMD_STATUS_PENDING       4u
#define RADIANT_PROFILE_FEC_CMD_STATUS_UNINITIALISED 0xFFu

/* Byte 1 of page 71 when no command has ever been received, and byte 2 when
 * there is no sequence number to report. */
#define RADIANT_PROFILE_FEC_CMD_NONE      0xFFu
#define RADIANT_PROFILE_FEC_CMD_NO_SEQ    0xFFu

/* ---------------------------------------------------------------------------
 * The encoders. Pure, out-param, 0 or -EINVAL - the same contract every other
 * page codec in this directory has, and each writes exactly eight bytes.
 * Reserved bytes are written (0xFF), never skipped, so an uninitialised body
 * cannot put stack contents on the air.
 * ---------------------------------------------------------------------------
 */

/*
 * Page 16 (0x10) General FE Data - Table 8-7, and the exact inverse of
 * radiant_profile_fec_decode_general().
 *
 * It takes radiant_profile_fec.h's DECODER struct on purpose, rather than a mirrored
 * transmit struct. The `_valid` members then mean "emit the real value" on the
 * way out and "the real value was emitted" on the way in, so a round-trip is
 * the identity and test_profile_fec_tx.c can assert exactly that. A second
 * struct would have made the round trip a field-by-field translation, which is
 * the place a scaling error hides.
 *
 * The three sentinels are written HERE from the flags, not by the caller:
 *   speed_valid == false      -> bytes 4-5 = 0xFFFF
 *   heart_rate_valid == false -> byte 6 = 0xFF
 *   distance_valid            -> capabilities BIT 2, and byte 3 goes out
 *                                unchanged either way. Distance has no invalid
 *                                value (SS8.5.2.3); zeroing byte 3 when the
 *                                bit is clear would be inventing one.
 */
int radiant_profile_fec_encode_general(const struct radiant_profile_fec_general *in,
			       uint8_t *out);

/*
 * Page 17 (0x11) General Settings - the incline REPORT, offset-recorded.
 *
 *   [0]    page number, 0x11
 *   [1..2] reserved, 0xFF
 *   [3]    cycle length, 0.01 m. On a treadmill this is STRIDE LENGTH; on a
 *          bike it is crank length, and the field is the same byte.
 *          0xFF is the not-supported sentinel.
 *   [4..5] incline, sint16 LE, 0.01 %, 0x7FFF invalid, +-100.00 % range
 *   [6]    resistance level, 0.5 % units, 0xFF invalid
 *   [7]    bits 0-3 capabilities, bits 4-7 FE state (Table 8-10)
 */
struct radiant_profile_fec_settings {
	uint8_t cycle_length_cm;  /* 0.01 m; RADIANT_PROFILE_COMMON_INVALID_U8 = absent */
	bool    cycle_length_valid;

	int32_t incline_centi_pct; /* -10000..+10000 */
	bool    incline_valid;     /* false emits 0x7FFF */

	uint8_t resistance_half_pct; /* 0.5 % units */
	bool    resistance_valid;

	uint8_t capabilities; /* low nibble, passed through */
	uint8_t state;        /* PROFILE_FEC_STATE_* */
	bool    lap_toggle;
};

int radiant_profile_fec_encode_settings(const struct radiant_profile_fec_settings *in,
				uint8_t *out);
int radiant_profile_fec_decode_settings(const uint8_t *body,
				struct radiant_profile_fec_settings *out);

/*
 * Page 19 (0x13) Specific Treadmill Data - offset-recorded.
 *
 *   [0]    page number, 0x13
 *   [1..3] reserved, 0xFF
 *   [4]    instantaneous cadence, STRIDES per minute, 0xFF invalid
 *   [5]    negative vertical distance, 0.1 m, u8 accumulator - the MAGNITUDE
 *          of descent, so it is unsigned and it counts UP while going down
 *   [6]    positive vertical distance, 0.1 m, u8 accumulator
 *   [7]    bits 0-1 capabilities, bits 4-7 FE state
 *
 * STRIDES, NOT STEPS, AND THE FACTOR IS TWO. One stride is two footfalls. BLE
 * RSC's cadence is steps per minute and every real client expects steps there,
 * so rsc_cadence = this x 2 - see radiant_ble_rscs_cadence_from_strides16() in
 * <radiant/radiant_ble_rscs.h>. One conversion helper and one test, or exactly one of the
 * three outputs this project emits will be wrong.
 */
#define RADIANT_PROFILE_FEC_TREADMILL_CAP_NEG_VERTICAL (1u << 0)
#define RADIANT_PROFILE_FEC_TREADMILL_CAP_POS_VERTICAL (1u << 1)

struct radiant_profile_fec_treadmill {
	uint8_t cadence_strides_min; /* 0xFF invalid */
	bool    cadence_valid;

	uint8_t neg_vertical_dm; /* 0.1 m accumulator, wraps, and is meant to */
	uint8_t pos_vertical_dm;
	uint8_t capabilities; /* PROFILE_FEC_TREADMILL_CAP_* */

	uint8_t state;
	bool    lap_toggle;
};

int radiant_profile_fec_encode_treadmill(const struct radiant_profile_fec_treadmill *in,
				 uint8_t *out);
int radiant_profile_fec_decode_treadmill(const uint8_t *body,
				 struct radiant_profile_fec_treadmill *out);

/*
 * Page 25 (0x19) Specific Trainer/Stationary Bike Data - Table 8-25, and the
 * exact inverse of radiant_profile_fec_decode_trainer() in radiant_profile_fec.c.
 *
 * It takes radiant_profile_fec.h's DECODER struct for the same reason
 * radiant_profile_fec_encode_general() does: one struct, so a round trip is the
 * identity and the test can say so.
 *
 *   cadence_valid == false -> byte 2 = 0xFF
 *   power_valid == false   -> the 12-bit field = 0xFFF, which by Table 8-25
 *                             condemns the accumulator in bytes 3-4 as well.
 *                             The accumulator still goes out unchanged: the
 *                             sentinel is the instantaneous field's, and a
 *                             receiver that honours it ignores both.
 *   inst_power_w >= 0xFFF  -> clamped to 0xFFE (4094 W). A valid reading that
 *                             happened to equal the sentinel would otherwise
 *                             invalidate itself and its accumulator.
 *
 * Byte 6's high nibble is the trainer status (Table 8-27) and byte 7's low
 * nibble the flags (Table 8-28); both pass through as whole nibbles.
 */
int radiant_profile_fec_encode_trainer(const struct radiant_profile_fec_trainer *in,
			       uint8_t *out);

/*
 * Page 18 (0x12) General FE Metabolic - optional, offset-recorded.
 *
 *   [0]    page number, 0x12
 *   [1]    reserved, 0xFF
 *   [2..3] instantaneous METs, u16 LE, 0.01, 0xFFFF invalid
 *   [4..5] caloric burn rate, u16 LE, 0.1 kcal/h, 0xFFFF invalid
 *   [6]    accumulated calories, u8 accumulator, 1 kcal
 *   [7]    bit 0 calories-enabled, bits 4-7 FE state
 */
#define RADIANT_PROFILE_FEC_METABOLIC_CAP_CALORIES (1u << 0)

struct radiant_profile_fec_metabolic {
	uint16_t mets_centi;      /* 0.01 METs */
	bool     mets_valid;
	uint16_t burn_rate_deci;  /* 0.1 kcal/h */
	bool     burn_rate_valid;
	uint8_t  calories;        /* kcal accumulator */
	uint8_t  capabilities;
	uint8_t  state;
	bool     lap_toggle;
};

int radiant_profile_fec_encode_metabolic(const struct radiant_profile_fec_metabolic *in,
				 uint8_t *out);
int radiant_profile_fec_decode_metabolic(const uint8_t *body,
				 struct radiant_profile_fec_metabolic *out);

/*
 * Page 54 (0x36) FE Capabilities - offset-recorded.
 *
 *   [0]    page number, 0x36
 *   [1..4] reserved, 0xFF
 *   [5..6] maximum resistance, u16 LE, 1 N, 0xFFFF invalid
 *   [7]    capabilities bit field, PROFILE_FEC_CAP_*
 */
struct radiant_profile_fec_capabilities {
	uint16_t max_resistance_n;
	bool     max_resistance_valid;
	uint8_t  capabilities; /* PROFILE_FEC_CAP_* */
};

int radiant_profile_fec_encode_capabilities(const struct radiant_profile_fec_capabilities *in,
				    uint8_t *out);
int radiant_profile_fec_decode_capabilities(const uint8_t *body,
				    struct radiant_profile_fec_capabilities *out);

/*
 * Page 71 (0x47) Command Status - offset-recorded.
 *
 *   [0]    page number, 0x47
 *   [1]    last received command id (the command PAGE number), 0xFF = none
 *   [2]    sequence number of that command, 0xFF = none
 *   [3]    command status, PROFILE_FEC_CMD_STATUS_*
 *   [4..7] response data, four bytes
 *
 * THE FOUR RESPONSE BYTES ARE THE COMMAND PAGE'S OWN BYTES [4..7], POSITION
 * FOR POSITION. That is why page 51's grade, which sits at bytes 5-6 of the
 * command, comes back at bytes 5-6 of the status - the echo is not re-packed
 * and a controller reads it with the same field offsets it wrote.
 */
struct radiant_profile_fec_cmd_status {
	uint8_t last_command; /* the command page number, or RADIANT_PROFILE_FEC_CMD_NONE */
	uint8_t sequence;
	uint8_t status;
	uint8_t data[4]; /* bytes [4..7] of the command being answered */
};

int radiant_profile_fec_encode_cmd_status(const struct radiant_profile_fec_cmd_status *in,
				  uint8_t *out);
int radiant_profile_fec_decode_cmd_status(const uint8_t *body,
				  struct radiant_profile_fec_cmd_status *out);

/* ---------------------------------------------------------------------------
 * The control pages, controller -> equipment. Decoders only: this project is
 * the equipment, and a controller is a different product.
 * ---------------------------------------------------------------------------
 */

/* Page 48 (0x30) Basic Resistance: [7] total resistance, 0.5 % units. */
struct radiant_profile_fec_cmd_basic_resistance {
	uint8_t resistance_half_pct;
};

int radiant_profile_fec_decode_basic_resistance(
	const uint8_t *body, struct radiant_profile_fec_cmd_basic_resistance *out);

/* Page 49 (0x31) Target Power: [6..7] target power, u16 LE, 0.25 W. */
struct radiant_profile_fec_cmd_target_power {
	uint16_t power_quarter_w;
};

int radiant_profile_fec_decode_target_power(const uint8_t *body,
				    struct radiant_profile_fec_cmd_target_power *out);

/*
 * Page 50 (0x32) Wind Resistance.
 *
 *   [5] wind resistance coefficient, 0.01 kg/m, 0xFF = use default
 *   [6] wind speed, km/h, BIASED BY +127 (so 127 on the wire is 0 km/h),
 *       0xFF = use default
 *   [7] drafting factor, 0.01, 0xFF = use default
 *
 * A TREADMILL HAS NOTHING TO DO WITH ANY OF IT, and that is not a reason to
 * refuse the page: SS8.8 makes an unsupported-but-well-formed command an
 * ACKNOWLEDGED command with a page 71 saying so, not a silence. Decoded so the
 * application can answer it correctly and then discard it.
 */
struct radiant_profile_fec_cmd_wind_resistance {
	uint8_t coefficient_centi; /* 0.01 kg/m */
	bool    coefficient_valid;
	int16_t wind_speed_kph;    /* already un-biased */
	bool    wind_speed_valid;
	uint8_t drafting_centi;    /* 0.01 */
	bool    drafting_valid;
};

#define RADIANT_PROFILE_FEC_WIND_SPEED_BIAS 127

int radiant_profile_fec_decode_wind_resistance(
	const uint8_t *body, struct radiant_profile_fec_cmd_wind_resistance *out);

/*
 * The inverse, for page 50's ON-REQUEST echo. SS10.1.3.1: an FE that supports
 * simulation mode shall make pages 50 and 51 available on request, carrying
 * the settings it is currently using. A `_valid` false writes the 0xFF "use
 * default" sentinel; a wind speed outside +-127 km/h is clamped to the edge
 * rather than wrapped, because a wrapped +128 is a 127 km/h headwind.
 */
int radiant_profile_fec_encode_wind_resistance(
	const struct radiant_profile_fec_cmd_wind_resistance *in, uint8_t *out);

/*
 * Page 51 (0x33) Track Resistance - THE INCLINE COMMAND.
 *
 *   [1..4] reserved
 *   [5..6] grade, u16 LE, Grade% = raw x 0.01 - 200.00, 0xFFFF = assume flat
 *   [7]    coefficient of rolling resistance, 5e-5 units, 0xFF = use default
 *
 * Byte 7 IS DECODED AND MUST NOT BE ACTED ON by a treadmill (SS8.8.4.2, p.59).
 * It is here so that page 71's echo can carry the bytes back unchanged and so
 * that a reader looking for it finds this sentence instead of assuming it was
 * forgotten.
 */
struct radiant_profile_fec_cmd_track_resistance {
	int32_t grade_centi_pct; /* 0 when the controller sent the sentinel */
	bool    grade_valid;     /* false = 0xFFFF was sent, treat as flat */
	uint8_t rolling_resistance; /* 5e-5 units; a treadmill ignores this */
	bool    rolling_resistance_valid;
};

int radiant_profile_fec_decode_track_resistance(
	const uint8_t *body, struct radiant_profile_fec_cmd_track_resistance *out);

/* The inverse, for page 51's on-request echo (see the page 50 encoder). The
 * grade goes through radiant_profile_fec_centi_pct_to_grade(), so it is clamped into
 * the representable span; grade_valid false writes 0xFFFF. */
int radiant_profile_fec_encode_track_resistance(
	const struct radiant_profile_fec_cmd_track_resistance *in, uint8_t *out);

/*
 * Page 55 (0x37) User Configuration - Table 8-47.
 *
 *   [1..2]            user weight, u16 LE, 0.01 kg, 0xFFFF invalid
 *   [3]               reserved, 0xFF
 *   [4] bits 0-3      bicycle wheel diameter offset, 1 mm, 0xF invalid
 *   [4] bits 4-7 +    bicycle weight, 12 bits, 0.05 kg: byte 4's HIGH nibble
 *   [5]               is the low 4 bits and byte 5 the high 8. 0xFFF invalid
 *   [6]               bicycle wheel diameter, 0.01 m, 0xFF invalid
 *   [7]               gear ratio, 0.03 units, 0x00 invalid - THE ONE FIELD ON
 *                     THIS PAGE WHOSE SENTINEL IS ZERO, because a gear ratio
 *                     of zero is not a gear
 *
 * A treadmill reads only the user weight (page 18's calorie estimate) and has
 * no wheel; a trainer reads all of it, because rider mass plus bike mass is
 * the m in SS8.8.4's gravitational and rolling terms.
 */
#define RADIANT_PROFILE_FEC_BIKE_WEIGHT_INVALID  0x0FFFu
#define RADIANT_PROFILE_FEC_WHEEL_OFFSET_INVALID 0x0Fu
#define RADIANT_PROFILE_FEC_WHEEL_DIAM_INVALID   0xFFu
#define RADIANT_PROFILE_FEC_GEAR_RATIO_INVALID   0x00u

struct radiant_profile_fec_cmd_user_config {
	uint16_t user_weight_10g; /* 0.01 kg */
	bool     user_weight_valid;

	uint16_t bike_weight_50g; /* 0.05 kg, 12 bits */
	bool     bike_weight_valid;
	uint8_t  wheel_offset_mm; /* 4 bits */
	bool     wheel_offset_valid;
	uint8_t  wheel_diameter_cm; /* 0.01 m */
	bool     wheel_diameter_valid;
	uint8_t  gear_ratio; /* 0.03 units */
	bool     gear_ratio_valid;
};

int radiant_profile_fec_decode_user_config(const uint8_t *body,
				   struct radiant_profile_fec_cmd_user_config *out);

/* The inverse - what a controller sends. Here so the packing is asserted as a
 * round trip; a `_valid` false writes that field's own sentinel. Returns
 * -EINVAL for a bike weight or wheel offset too wide for its field rather
 * than silently masking it into a different number. */
int radiant_profile_fec_encode_user_config(
	const struct radiant_profile_fec_cmd_user_config *in, uint8_t *out);

/*
 * Page 70 (0x46) Request Data Page.
 *
 *   [5] bit 7 = answer with an acknowledged message; bits 0-6 = how many times
 *       to transmit the requested page
 *   [6] the requested page number
 *   [7] command type: 1 request data page, 2 request ANT-FS session,
 *       3 request data page from slave, 4 data page set
 */
#define RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE       1u
#define RADIANT_PROFILE_FEC_REQUEST_CMD_ANTFS_SESSION   2u
#define RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE_SLAVE 3u
#define RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE_SET   4u

struct radiant_profile_fec_cmd_request {
	uint8_t page;         /* the page being asked for */
	uint8_t tx_count;     /* how many times to send it; 0x80 on the wire is ack */
	bool    acknowledged; /* byte 5 bit 7 */
	uint8_t command_type;
};

int radiant_profile_fec_decode_request(const uint8_t *body,
			       struct radiant_profile_fec_cmd_request *out);

/* ---------------------------------------------------------------------------
 * The master
 * ---------------------------------------------------------------------------
 *
 * THE INTERLEAVE IS A SPEC REQUIREMENT AND NOT A PREFERENCE, AND IT IS NOT THE
 * 119/120/121 CADENCE radiant_profile_sched.c IMPLEMENTS. SS10.1, p.68:
 *
 *   - page 16 twice consecutively every 4 messages, OR once every 5th
 *   - the equipment-specific page (19 for a treadmill) at least once every 5
 *   - pages 17 and 18 at least once every 20
 *   - common pages 80 and 81 as TWO CONSECUTIVE background pages every 66
 *
 * 66 is not 121, so the common-page pair CANNOT come out of radiant_profile_sched.c's
 * built-in cadence, whose 119/120-of-121 placement is hard-coded to
 * RADIANT_PROFILE_TLM_CYCLE. This profile therefore leaves cfg.common_80 and
 * cfg.common_81 NULL and claims those two slots through the CLIENT SEAM
 * instead, which is what the seam is for ("a client family with no descriptor
 * configures cfg.desc = NULL and gets the interleave with the descriptor slots
 * simply absent" - radiant_profile_sched.h). radiant_profile_fec_tx_next() then reports them
 * back as RADIANT_PROFILE_SLOT_COMMON_80/81 rather than RADIANT_PROFILE_SLOT_CLIENT, so a
 * caller counting common pages counts the right thing.
 *
 * THE SCHEDULE, as a five-message group. Group g, slot i in 0..4:
 *
 *   i = 0, 1   page 16                (twice consecutively, every group)
 *   i = 2, 3   the equipment-specific page, twice so one survives a
 *              substitution: page 25 when cfg.equipment_type is
 *              RADIANT_PROFILE_FEC_TYPE_TRAINER, page 19 for anything else
 *   i = 4      page 17, or page 18 when metabolic is enabled - alternating
 *
 *   every 13th group (65 messages, which is <= 66) slots 3 and 4 become
 *   pages 80 and 81 instead - consecutive, as required.
 *
 * Worst-case gaps, which is the only way to check a rule stated as "at least
 * once every N": page 16 appears at least once in every 4 consecutive
 * messages; page 19 at least once in every 5; page 17 at least once in every
 * 15 (10 in the steady state, plus one displaced group); page 18 the same when
 * enabled. test_profile_fec_tx.c asserts all four over 264 messages rather
 * than trusting this paragraph.
 */

/* The group and cycle constants, named so the test can assert against the
 * same numbers the encoder uses rather than against copies of them. */
#define RADIANT_PROFILE_FEC_TX_GROUP_SLOTS      5u
#define RADIANT_PROFILE_FEC_TX_COMMON_GROUP     13u /* every 13th group = every 65 messages */
#define RADIANT_PROFILE_FEC_TX_COMMON_INTERVAL  (RADIANT_PROFILE_FEC_TX_GROUP_SLOTS * \
					 RADIANT_PROFILE_FEC_TX_COMMON_GROUP)

/* SS10.1's four numbers, as the assertions test_profile_fec_tx.c makes. */
#define RADIANT_PROFILE_FEC_TX_MAX_GAP_16       5u
#define RADIANT_PROFILE_FEC_TX_MAX_GAP_19       5u
#define RADIANT_PROFILE_FEC_TX_MAX_GAP_SETTINGS 20u

struct radiant_profile_fec_tx_cfg {
	/*
	 * Common pages 80 and 81.
	 *
	 * PAGE 82 IS DELIBERATELY ABSENT FROM THIS MASTER. Every other profile
	 * in this directory offers it behind a `common_82_every` cadence, and
	 * this one does not, for a reason worth writing down rather than
	 * rediscovering: the interleave above is a five-message group whose
	 * every slot is spoken for by SS10.1, and page 82 has nowhere to ride
	 * except the settings slot, where it would compete with pages 17 and 18
	 * for the 20-message budget those two already fill. A mains-powered
	 * treadmill has no battery to report, so the field it would fill is
	 * PROFILE_COMMON_INVALID_* anyway. A battery-powered FE that wants it
	 * should widen the group rather than borrow a slot.
	 */
	struct radiant_profile_common_id id;

	/* Table 8-8's equipment type. It also picks the equipment-specific
	 * page in slots 2 and 3: RADIANT_PROFILE_FEC_TYPE_TRAINER sends page 25, and
	 * every other value sends page 19, which is this master's original
	 * (treadmill) behaviour, byte for byte. A trainer must also answer
	 * page 17 (SS10.1.2.6 makes its resistance field mandatory), which the
	 * settings slot already sends. */
	uint8_t equipment_type;

	/* Page 54, answered on request and never broadcast unasked. */
	struct radiant_profile_fec_capabilities caps;

	/* Emit page 18 in the settings slot, alternating with page 17. A
	 * machine that cannot estimate calories should leave this false rather
	 * than send 0xFFFF twice a minute. */
	bool metabolic;
};

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
/* ---------------------------------------------------------------------------
 * The provenance slot-3 seam (radiant_profile_fec_tx_set_ext())
 * ---------------------------------------------------------------------------
 *
 * docs/radiant-provenance-spec.md 12.3.11, F1 to F5, enforced here and never trusted
 * to the client. Compiled only with CONFIG_RADIANT_SEC_PROVENANCE; with no
 * client attached the master transmits exactly what it does without the
 * symbol.
 *
 *   F1  The client is asked only for an AVAILABLE slot 3: group slot 3 of a
 *       group that is not the common-page group (whose slot 3 is page 80).
 *       Slots 0, 1, 2 and 4 never carry its page, so every interleave rule
 *       above holds with every available slot 3 taken.
 *   F2  While the client has nothing pending, slot 3 is chosen exactly as
 *       with no client: alternate page 71 and on-request when both are pending.
 *   F3  While it has, each available slot 3 goes to the first pending class
 *       after the class that took the previous available slot 3, cyclically
 *       page 71, on-request, provenance. A slot 3 no class took leaves that
 *       order where it was. A refused provenance page stays pending (and
 *       its turn is spent); a refused page 71 or on-request page is handled
 *       as with provenance off.
 *   F4  So page 71 waits at most 14 messages (19 across a common group).
 *   F5  And provenance gets at least one of every three available slots 3
 *       while pending.
 *
 * Which provenance page goes in a provenance slot (checkpoints first, a
 * pending notice or transfer owed one slot in three: 12.3.8) is the client's
 * choice, made in claim() and committed in sent().
 */

/* A claimed body's byte [0] must be in FE-C's manufacturer-specific range
 * (non-toggle type, docs/device-profiles.md 3.4): the seam never puts on the
 * air a page a legacy receiver would read as FE-C data, a common page or a
 * command status. A claim below it is refused as if the client had nothing
 * (12.3.11 F3). */
#define RADIANT_PROFILE_FEC_TX_EXT_PAGE_FIRST 0xE0u

/* The three classes on slot 3, in F3's cyclic order. */
#define RADIANT_PROFILE_FEC_TX_CLASS_STATUS  0u /* page 71 */
#define RADIANT_PROFILE_FEC_TX_CLASS_REQUEST 1u /* the page 70 on-request page */
#define RADIANT_PROFILE_FEC_TX_CLASS_EXT     2u /* provenance */
#define RADIANT_PROFILE_FEC_TX_CLASSES       3u

/* F4's bounds, in messages waited, as the tests assert them. */
#define RADIANT_PROFILE_FEC_TX_EXT_MAX_WAIT_71        14u
#define RADIANT_PROFILE_FEC_TX_EXT_MAX_WAIT_71_COMMON 19u

/*
 * The client.
 *
 * claim(body, user): a PEEK. Return true and fill body[8] with the page the
 * client wants sent now; false when it has nothing pending. The seam asks on
 * every available slot 3, INCLUDING slots it then gives to page 71 or the
 * on-request page (F2 needs to know whether provenance is pending before it
 * picks), so claim() must not consume, count or advance anything: only sent()
 * says the page went out.
 *
 * sent(body, transmitted, user): called EXACTLY ONCE for every claim() that
 * returned true, with the body that claim() filled:
 *   - false at once, from inside the same radiant_profile_fec_tx_next(), when
 *     another class took the slot or the seam refused the body;
 *   - otherwise from radiant_profile_fec_tx_result() with the caller's
 *     verdict, or, if the caller reported nothing, from the next
 *     radiant_profile_fec_tx_next() with true (its bytes may be on the air).
 * transmitted false leaves the page the client's to send: nothing is lost.
 * The slot itself is spent, though - the radio repeats its old buffer, so
 * the message goes out and counts toward page 71's F4 wait - and provenance
 * does not get that turn back, so refusals can never hold page 71 off.
 *
 * MATCHING sent() TO WHAT THE CLIENT HOLDS. sent(body, true) is about the
 * eight bytes given, which may no longer be the client's current page (the
 * latch may have replaced a checkpoint between claim() and sent()). The
 * client compares the whole body, or a sequence number inside it, and marks
 * a page sent only when it matches; it never marks "whatever is current".
 *
 * THREADS. Both run inside radiant_profile_fec_tx_next() or
 * radiant_profile_fec_tx_result(), so on whatever thread the caller drives
 * the master from - in apps/trainer, radiant's event thread and the system
 * workqueue. They must not block, must run no AES or PSA call and must not
 * call back into this module: not next() (returns RADIANT_PROFILE_SLOT_IDLE
 * nested), set_ext() (-EBUSY), result() (does nothing), and not the
 * unguarded command_answered(), request() or any setter either, since the
 * slot's pending flags were read before claim() ran. The page claim() copies
 * must be FINISHED and handed over atomically by whoever builds it (a
 * spinlock around an 8-byte copy, or an equivalent), so a claim never pairs
 * one page's payload with another's MAC.
 *
 * THE CALLER'S OBLIGATIONS, without which F1 holds at this seam but not on
 * the air (12.3.11: F1 is an on-air property, and these are its device
 * requirements):
 *   - one radiant_profile_fec_tx_next(), the radio write of exactly that
 *     body, and radiant_profile_fec_tx_result() with the write's verdict, as
 *     ONE serialised step: no other next() or write in between, from any
 *     thread. Two threads that each call next() under a lock and write after
 *     releasing it can swap two writes and put a provenance body in slot 4's
 *     buffer;
 *   - the write before the next message leaves (the next EVENT_TX): a late
 *     write means the radio repeats the provenance page in slot 4's message.
 *     This module counts next() calls, not messages on the air, and cannot
 *     see either case.
 */
struct radiant_profile_fec_tx_ext {
	bool (*claim)(uint8_t *body, void *user);
	void (*sent)(const uint8_t *body, bool transmitted, void *user);
	void *user;
};
#endif /* CONFIG_RADIANT_SEC_PROVENANCE */

struct radiant_profile_fec_tx {
	struct radiant_profile_fec_tx_cfg cfg;
	struct radiant_profile_sched      sched;

	/* The live page contents. The node writes these through the setters
	 * below and this module never reads a clock or a sensor. */
	struct radiant_profile_fec_general    general;
	struct radiant_profile_fec_settings   settings;
	struct radiant_profile_fec_treadmill  treadmill;
	struct radiant_profile_fec_trainer    trainer;
	struct radiant_profile_fec_metabolic  metabolic;
	struct radiant_profile_fec_cmd_status status;

	/* The simulation settings in use, echoed by pages 50 and 51 on
	 * request. Store-only: nothing here acts on them. */
	struct radiant_profile_fec_cmd_wind_resistance  wind;
	struct radiant_profile_fec_cmd_track_resistance track;

	/* The user configuration in use, echoed by page 55 on request.
	 * Store-only, like the two above; every field starts invalid. */
	struct radiant_profile_fec_cmd_user_config      user;
	/* radiant_profile_fec_tx_set_user() has been called: only then is
	 * page 55 served on request. */
	bool user_set;

	/* Transmitted messages, and the position within the five-message
	 * group. Advanced once per emitted message by radiant_profile_fec_tx_next(),
	 * never by the engine - a slot the engine declined is not a message. */
	uint32_t messages;
	uint32_t group;
	uint8_t  group_slot;

	/* Alternates the settings slot between pages 17 and 18. */
	bool settings_slot_is_metabolic;

	/* A page 70 asked for something; deliver it on its slot 3 turns,
	 * `on_request_left` times. */
	uint8_t on_request_page;
	uint8_t on_request_left;

	/* Set when a control page has been answered and page 71 is still owed. */
	bool status_pending;
	/* Last status/request turn, used to break ties while provenance is idle
	 * or absent. False at init gives the first tie to status. */
	bool slot3_last_reply_was_status;

	uint8_t rotation[1];

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/* The provenance client (radiant_profile_fec_tx_set_ext()). */
	struct radiant_profile_fec_tx_ext ext;
	bool    have_ext;
	/* Inside next() or result(): the re-entry guard. */
	bool    in_ext;
	/* F3: the class that took the previous available slot 3, and the one
	 * before a provenance page took it (restored if that transmit is
	 * refused). Survive removing and reinstalling a client. */
	uint8_t slot3_last;
	uint8_t slot3_before_ext;
	/* Inside next(): this slot carries the client's page. */
	bool    ext_staged;
	/* The slot the last next() handed out, until its result is in. */
	bool    slot_open;
	bool    slot_ext;    /* ... it carried the client's page */
	bool    slot_notify; /* ... and that client is still installed */
	uint8_t ext_body[8]; /* ... which was this */
#endif
};

int radiant_profile_fec_tx_init(struct radiant_profile_fec_tx *tx,
			const struct radiant_profile_fec_tx_cfg *cfg);

/* ---------------------------------------------------------------------------
 * What the node tells this module. All plain stores: no locks, and reached
 * only from the system workqueue and the radio callback, exactly as
 * radiant_profile_hr is (see apps/hrm_ble/src/hrm_sensor.h's context rules).
 * ---------------------------------------------------------------------------
 */

/* Page 16's fields. The struct is copied, so a caller may reuse its own. */
void radiant_profile_fec_tx_set_general(struct radiant_profile_fec_tx *tx,
				const struct radiant_profile_fec_general *g);
void radiant_profile_fec_tx_set_settings(struct radiant_profile_fec_tx *tx,
				 const struct radiant_profile_fec_settings *s);
void radiant_profile_fec_tx_set_treadmill(struct radiant_profile_fec_tx *tx,
				  const struct radiant_profile_fec_treadmill *t);
void radiant_profile_fec_tx_set_metabolic(struct radiant_profile_fec_tx *tx,
				  const struct radiant_profile_fec_metabolic *m);
void radiant_profile_fec_tx_set_trainer(struct radiant_profile_fec_tx *tx,
				const struct radiant_profile_fec_trainer *t);

/* The settings pages 50 and 51 echo on request. Store-only, like every setter
 * here: the node decides what a command means and tells this module what to
 * report back. */
void radiant_profile_fec_tx_set_wind(struct radiant_profile_fec_tx *tx,
			     const struct radiant_profile_fec_cmd_wind_resistance *w);
void radiant_profile_fec_tx_set_track(struct radiant_profile_fec_tx *tx,
			      const struct radiant_profile_fec_cmd_track_resistance *t);

/* The user configuration page 55 echoes on request (SS10.1.3.1: a simulation
 * FE applies page 55, and Common Pages SS6.2 lets a controller ask for any
 * page the FE supports). A bike weight or wheel offset that cannot be
 * represented is stored as invalid, so the echo always encodes. */
void radiant_profile_fec_tx_set_user(struct radiant_profile_fec_tx *tx,
				     const struct radiant_profile_fec_cmd_user_config *u);

/*
 * Record the answer to a control page and arm the page 71 that owes it.
 *
 * `command_page` is the page number of the command being answered,
 * `sequence` the sequence number it carried, `status` a
 * PROFILE_FEC_CMD_STATUS_* value and `data4` the command's own bytes [4..7],
 * which go back out unchanged. `data4` may be NULL, which sends four 0xFF.
 *
 * The status page takes one available slot 3 and shares those slots with
 * requested pages. Further answers refresh the pending status payload.
 */
void radiant_profile_fec_tx_command_answered(struct radiant_profile_fec_tx *tx,
				     uint8_t command_page, uint8_t sequence,
				     uint8_t status, const uint8_t *data4);

/*
 * A page 70 arrived. Deliver `page` on the next `count` request turns in
 * available slots 3, sharing those slots with command status.
 *
 * Returns 0, or -ENOTSUP for a page this master cannot produce on request.
 * Supported: 17, 50, 51, 54, 71, 80 and 81, and 55 once the node has called
 * radiant_profile_fec_tx_set_user() (before that, -ENOTSUP as for any page the
 * node does not keep). Page 17 is in the rotation too,
 * but SS10.1.3.1 has the general settings page answer a request on any
 * controllable FE; 50 and 51 are the simulation settings, which are
 * available on request and never broadcast; 55 is the user configuration
 * in use (radiant_profile_fec_tx_set_user()). `count` 0 is treated as 1.
 *
 * THERE IS ONE ON-REQUEST SLOT. A request that arrives before the previous one
 * has been fully served replaces it (the earlier page's remaining copies are
 * dropped). A controller that asks for two pages back to back gets the second;
 * it retries the first, as Common Pages SS6.2 expects of a requester that saw
 * no answer.
 *
 * A PAGE 70 IS NOT A CONTROL PAGE, and neither outcome is answered with a
 * page 71: SS8.12.3.1 [MD_FEC_001] says page 71's command ID "shall NOT be
 * set to the value of a request message data page, i.e. common page 70", and
 * an unsupported request is answered by not responding (Common Pages Rev 3.1
 * SS6.2). The caller must not call radiant_profile_fec_tx_command_answered()
 * for a page 70, nor advance its page-71 sequence number (SS8.12.3.2 counts
 * supported COMMANDS). Answering page 70 with page 71 would also overwrite
 * the very status a controller asks page 71 for (SS6.4.1, Figure 6-2).
 */
int radiant_profile_fec_tx_request(struct radiant_profile_fec_tx *tx, uint8_t page,
			   uint8_t count);

/* Page 70 byte 5 = 0x80 ("until a successful acknowledge") is answered with
 * this many broadcast copies, because FE-C forbids the acknowledged reply
 * (see radiant_profile_fec_tx_handle_request()). */
#define RADIANT_PROFILE_FEC_TX_REQUEST_UNTIL_ACK_COUNT 4u

/*
 * A whole page 70, decoded and scheduled: the entry point a node uses.
 *
 *   - command type 1 (request data page) only; anything else -ENOTSUP;
 *   - byte 5 bit 7, "reply acknowledged if possible", is honoured as FE-C
 *     defines it: the reply is BROADCAST. Fitness Equipment Rev 5.0 SS10.3
 *     [MD_0006]: FE "shall only send broadcast messages ... and shall never
 *     send acknowledged or burst messages" (and SS8.12.3 again for page 71).
 *     Bits 0-6 still give the count; 0x80 sends
 *     RADIANT_PROFILE_FEC_TX_REQUEST_UNTIL_ACK_COUNT copies;
 *   - byte 5 = 0x00 is reserved as invalid: -EINVAL, nothing scheduled;
 *   - otherwise radiant_profile_fec_tx_request()'s 0 / -ENOTSUP.
 *
 * Whatever it returns, the caller sends NO page 71 (see above).
 */
int radiant_profile_fec_tx_handle_request(struct radiant_profile_fec_tx *tx,
					  const uint8_t *body);

/*
 * Fill `body` with the next message and say what it was.
 *
 * RADIANT_PROFILE_SLOT_COMMON_80 and RADIANT_PROFILE_SLOT_COMMON_81 are returned for the
 * client-claimed common pair, not RADIANT_PROFILE_SLOT_CLIENT - see the interleave
 * block above for why the pair comes through the seam at all.
 */
enum radiant_profile_slot_kind radiant_profile_fec_tx_next(struct radiant_profile_fec_tx *tx,
					   uint8_t *body);

/* The message index the next call will serve, for a test that wants to assert
 * a cadence without counting its own calls. */
uint32_t radiant_profile_fec_tx_messages(const struct radiant_profile_fec_tx *tx);

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
/*
 * Attach the provenance client (struct radiant_profile_fec_tx_ext above);
 * NULL detaches it. The FE-C provenance glue's entry point.
 *
 * -EINVAL without both callbacks; -EBUSY when a client is already attached
 * (detach it first: nothing is replaced silently) or when called from inside
 * claim() or sent(). A slot still open when the client is detached is settled
 * without calling its sent(), so a client detached and re-attached inside one
 * slot may send that page again (harmless: pages carry their own counter).
 * The F3 order is kept across a detach but not advanced while no client is
 * attached (12.3.11 F3); any starting point still gives F4 and F5, since at
 * most two other classes ever precede provenance or page 71.
 */
int radiant_profile_fec_tx_set_ext(struct radiant_profile_fec_tx *tx,
				   const struct radiant_profile_fec_tx_ext *ext);

/*
 * The caller's verdict on the slot the last radiant_profile_fec_tx_next()
 * handed out: true when the radio took the body
 * (radiant_ant_broadcast_message_tx() returned success), false when it
 * refused it. Call it once per non-idle slot when a client is attached, under
 * the same serialisation as radiant_profile_fec_tx_next(); a second call for
 * the same slot does nothing, and with no client attached it changes nothing
 * this module transmits.
 *
 * A REFUSED WRITE LEAVES THE RADIO'S BUFFER AS IT WAS, so the radio repeats
 * the previous page in that message. A refused provenance write at slot 3
 * therefore repeats slot 2's equipment page (harmless); a refused write at
 * slot 4 repeats the provenance page that slot 3 carried, outside slot 3,
 * which F1 forbids. This module cannot see the radio: the caller that wants
 * F1 on the air under refusals rewrites slot 4's page before the next
 * message leaves (see the caller's obligations above).
 */
void radiant_profile_fec_tx_result(struct radiant_profile_fec_tx *tx,
				   bool transmitted);
#endif /* CONFIG_RADIANT_SEC_PROVENANCE */

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PROFILE_FEC_TX_H_ */
