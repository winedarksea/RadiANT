/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_fec_tx.c - ANT+ Fitness Equipment Control, device type 0x11, the
 * transmit half. See radiant_profile_fec_tx.h for the provenance, the honesty block
 * about how strongly each layout below is cited, the grade/incline trap and
 * the SS10.1 interleave.
 *
 * No cryptography in this file and no call to radiant_sec. No radiant header
 * and no bridge header, direct or transitive - the same claim radiant_profile_fec.c,
 * radiant_profile_hr.c and radiant_profile_power.c make about themselves, and the include list
 * is the check.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_fec.h>
#include <radiant/radiant_profile_fec_tx.h>
#include <radiant/radiant_profile_sched.h>

/* Byte 7's two nibbles, assembled the way radiant_profile_fec.c's decode_fe_state()
 * takes them apart: bits 0-2 of the HIGH nibble are the state and bit 3 of it
 * is the lap toggle, i.e. bit 7 of the byte. Masking the state to three bits
 * here is what stops a caller's out-of-range state silently setting the lap
 * toggle - the exact aliasing the decoder side warns about, arriving from the
 * other direction. */
static uint8_t encode_fe_state(uint8_t caps_nibble, uint8_t state,
			       bool lap_toggle)
{
	uint8_t byte7 = (uint8_t)(caps_nibble & 0x0Fu);

	byte7 |= (uint8_t)((state & 0x07u) << 4);
	if (lap_toggle) {
		byte7 |= 0x80u;
	}
	return byte7;
}

static void split_fe_state(uint8_t byte7, uint8_t *state, bool *lap_toggle)
{
	*state = (uint8_t)((byte7 >> 4) & 0x07u);
	*lap_toggle = ((byte7 & 0x80u) != 0u);
}

static void put_le16(uint8_t *out, uint16_t value)
{
	out[0] = (uint8_t)(value & 0xFFu);
	out[1] = (uint8_t)((value >> 8) & 0xFFu);
}

static uint16_t get_le16(const uint8_t *body)
{
	return (uint16_t)body[0] | (uint16_t)((uint16_t)body[1] << 8);
}

/* ── Grade and incline ──────────────────────────────────────────────────── */

int32_t radiant_profile_fec_grade_to_centi_pct(uint16_t raw, bool *valid)
{
	if (raw == RADIANT_PROFILE_FEC_GRADE_INVALID) {
		if (valid != NULL) {
			*valid = false;
		}
		/* SS8.8.4.1: an FE that receives the invalid value assumes flat
		 * ground. Returning the last grade instead would leave a
		 * treadmill climbing because the controller went quiet. */
		return 0;
	}
	if (valid != NULL) {
		*valid = true;
	}
	/* SS8.8.4.1 tops the field at 40000 (+200.00 %). Raw 40001..65534 is
	 * out of spec but not the sentinel, so it stays valid and lands on
	 * the edge - the same clamp the inverse applies below. Unbounded,
	 * 0xFFFE read as +455.34 %. */
	if ((int32_t)raw - (int32_t)RADIANT_PROFILE_FEC_GRADE_ZERO_RAW >
	    RADIANT_PROFILE_FEC_GRADE_MAX_CENTI_PCT) {
		return RADIANT_PROFILE_FEC_GRADE_MAX_CENTI_PCT;
	}
	/* The bias, and the one line in this file where a missing cast would
	 * matter: raw is unsigned and the result is routinely negative. */
	return (int32_t)raw - (int32_t)RADIANT_PROFILE_FEC_GRADE_ZERO_RAW;
}

uint16_t radiant_profile_fec_centi_pct_to_grade(int32_t centi_pct)
{
	if (centi_pct < RADIANT_PROFILE_FEC_GRADE_MIN_CENTI_PCT) {
		centi_pct = RADIANT_PROFILE_FEC_GRADE_MIN_CENTI_PCT;
	} else if (centi_pct > RADIANT_PROFILE_FEC_GRADE_MAX_CENTI_PCT) {
		centi_pct = RADIANT_PROFILE_FEC_GRADE_MAX_CENTI_PCT;
	}
	return (uint16_t)(centi_pct + (int32_t)RADIANT_PROFILE_FEC_GRADE_ZERO_RAW);
}

/* ── Page 16 (0x10) General FE Data ─────────────────────────────────────── */

int radiant_profile_fec_encode_general(const struct radiant_profile_fec_general *in,
			       uint8_t *out)
{
	uint8_t caps;

	if (in == NULL || out == NULL) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_FEC_PAGE_GENERAL;
	/* Table 8-8: bits 5-7 are "Do Not Interpret" and go out clear, which
	 * is what the decoder masks off anyway. */
	out[1] = (uint8_t)(in->equipment_type & RADIANT_PROFILE_FEC_TYPE_MASK);
	out[2] = in->elapsed_time_qs;
	/* Byte 3 goes out unchanged whether or not the enable bit is set:
	 * distance has no invalid value (SS8.5.2.3), so zeroing it here would
	 * be inventing one. */
	out[3] = in->distance_m;

	put_le16(&out[4], in->speed_valid ? in->speed_mm_s
					  : RADIANT_PROFILE_FEC_INVALID_SPEED);
	out[6] = in->heart_rate_valid ? in->heart_rate_bpm
				      : RADIANT_PROFILE_FEC_INVALID_HR;

	caps = (uint8_t)(in->hr_source & 0x03u);
	if (in->distance_valid) {
		caps |= (uint8_t)(1u << 2);
	}
	if (in->speed_virtual) {
		caps |= (uint8_t)(1u << 3);
	}
	out[7] = encode_fe_state(caps, in->state, in->lap_toggle);

	return 0;
}

/* ── Page 17 (0x11) General Settings ────────────────────────────────────── */

int radiant_profile_fec_encode_settings(const struct radiant_profile_fec_settings *in,
				uint8_t *out)
{
	int32_t incline;

	if (in == NULL || out == NULL) {
		return -EINVAL;
	}
	if (in->incline_valid &&
	    (in->incline_centi_pct < RADIANT_PROFILE_FEC_INCLINE_MIN_CENTI_PCT ||
	     in->incline_centi_pct > RADIANT_PROFILE_FEC_INCLINE_MAX_CENTI_PCT)) {
		/* SS10.1.2.1 gives +-100.00 % as the field's range. Refusing is
		 * better than truncating: a truncated incline is a number a
		 * head unit will display without complaint. */
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_FEC_PAGE_SETTINGS;
	out[1] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[2] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[3] = in->cycle_length_valid ? in->cycle_length_cm
				       : RADIANT_PROFILE_COMMON_INVALID_U8;

	incline = in->incline_valid ? in->incline_centi_pct
				    : RADIANT_PROFILE_FEC_INCLINE_INVALID;
	/* Two's complement into a u16, which is what the wire carries. The
	 * cast chain is explicit because a negative int32 narrowed straight to
	 * uint8_t is implementation-defined ground nobody should stand on. */
	put_le16(&out[4], (uint16_t)(int16_t)incline);

	out[6] = in->resistance_valid ? in->resistance_half_pct
				      : RADIANT_PROFILE_COMMON_INVALID_U8;
	out[7] = encode_fe_state(in->capabilities, in->state, in->lap_toggle);

	return 0;
}

int radiant_profile_fec_decode_settings(const uint8_t *body,
				struct radiant_profile_fec_settings *out)
{
	int16_t incline;

	if (body == NULL || out == NULL) {
		return -EINVAL;
	}
	if (body[0] != RADIANT_PROFILE_FEC_PAGE_SETTINGS) {
		return -EINVAL;
	}

	out->cycle_length_cm = body[3];
	out->cycle_length_valid = (body[3] != RADIANT_PROFILE_COMMON_INVALID_U8);

	incline = (int16_t)get_le16(&body[4]);
	out->incline_valid = ((int32_t)incline != RADIANT_PROFILE_FEC_INCLINE_INVALID);
	out->incline_centi_pct = out->incline_valid ? (int32_t)incline : 0;

	out->resistance_half_pct = body[6];
	out->resistance_valid = (body[6] != RADIANT_PROFILE_COMMON_INVALID_U8);

	out->capabilities = (uint8_t)(body[7] & 0x0Fu);
	split_fe_state(body[7], &out->state, &out->lap_toggle);

	return 0;
}

/* ── Page 19 (0x13) Specific Treadmill Data ─────────────────────────────── */

int radiant_profile_fec_encode_treadmill(const struct radiant_profile_fec_treadmill *in,
				 uint8_t *out)
{
	if (in == NULL || out == NULL) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_FEC_PAGE_TREADMILL;
	out[1] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[2] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[3] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[4] = in->cadence_valid ? in->cadence_strides_min
				   : RADIANT_PROFILE_FEC_INVALID_CADENCE;
	/* Both vertical distances are accumulators in 0.1 m and both are
	 * unsigned: the negative one carries the MAGNITUDE of descent, so it
	 * counts up while the belt is going down. */
	out[5] = in->neg_vertical_dm;
	out[6] = in->pos_vertical_dm;
	out[7] = encode_fe_state((uint8_t)(in->capabilities & 0x03u), in->state,
				 in->lap_toggle);

	return 0;
}

int radiant_profile_fec_decode_treadmill(const uint8_t *body,
				 struct radiant_profile_fec_treadmill *out)
{
	if (body == NULL || out == NULL) {
		return -EINVAL;
	}
	if (body[0] != RADIANT_PROFILE_FEC_PAGE_TREADMILL) {
		return -EINVAL;
	}

	out->cadence_strides_min = body[4];
	out->cadence_valid = (body[4] != RADIANT_PROFILE_FEC_INVALID_CADENCE);
	out->neg_vertical_dm = body[5];
	out->pos_vertical_dm = body[6];
	out->capabilities = (uint8_t)(body[7] & 0x03u);
	split_fe_state(body[7], &out->state, &out->lap_toggle);

	return 0;
}

/* ── Page 25 (0x19) Specific Trainer/Stationary Bike Data ───────────────── */

int radiant_profile_fec_encode_trainer(const struct radiant_profile_fec_trainer *in,
			       uint8_t *out)
{
	uint16_t inst;

	if (in == NULL || out == NULL) {
		return -EINVAL;
	}

	if (!in->power_valid) {
		inst = RADIANT_PROFILE_FEC_INVALID_INST_POWER;
	} else if (in->inst_power_w >= RADIANT_PROFILE_FEC_INVALID_INST_POWER) {
		/* A real 4095 W would BE the sentinel, and would take the
		 * accumulator down with it. The edge is the honest answer. */
		inst = (uint16_t)(RADIANT_PROFILE_FEC_INVALID_INST_POWER - 1u);
	} else {
		inst = in->inst_power_w;
	}

	out[0] = RADIANT_PROFILE_FEC_PAGE_TRAINER;
	out[1] = in->event_count;
	out[2] = in->cadence_valid ? in->cadence_rpm
				   : RADIANT_PROFILE_FEC_INVALID_CADENCE;
	/* Bytes 3-4, one earlier than Bicycle Power page 0x10's - see
	 * radiant_profile_fec.h. */
	put_le16(&out[3], in->acc_power_w);
	/* 1.5 bytes: byte 5 the low 8 bits, byte 6's LOW nibble the high 4,
	 * and byte 6's HIGH nibble the trainer status. */
	out[5] = (uint8_t)(inst & 0xFFu);
	out[6] = (uint8_t)(((inst >> 8) & 0x0Fu) |
			   (uint8_t)((in->trainer_status & 0x0Fu) << 4));
	out[7] = encode_fe_state(in->flags, in->state, in->lap_toggle);

	return 0;
}

/* ── Page 18 (0x12) General FE Metabolic ────────────────────────────────── */

int radiant_profile_fec_encode_metabolic(const struct radiant_profile_fec_metabolic *in,
				 uint8_t *out)
{
	if (in == NULL || out == NULL) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_FEC_PAGE_METABOLIC;
	out[1] = RADIANT_PROFILE_COMMON_INVALID_U8;
	put_le16(&out[2], in->mets_valid ? in->mets_centi
					 : RADIANT_PROFILE_COMMON_INVALID_U16);
	put_le16(&out[4], in->burn_rate_valid ? in->burn_rate_deci
					      : RADIANT_PROFILE_COMMON_INVALID_U16);
	out[6] = in->calories;
	out[7] = encode_fe_state((uint8_t)(in->capabilities & 0x0Fu), in->state,
				 in->lap_toggle);

	return 0;
}

int radiant_profile_fec_decode_metabolic(const uint8_t *body,
				 struct radiant_profile_fec_metabolic *out)
{
	if (body == NULL || out == NULL) {
		return -EINVAL;
	}
	if (body[0] != RADIANT_PROFILE_FEC_PAGE_METABOLIC) {
		return -EINVAL;
	}

	out->mets_centi = get_le16(&body[2]);
	out->mets_valid = (out->mets_centi != RADIANT_PROFILE_COMMON_INVALID_U16);
	out->burn_rate_deci = get_le16(&body[4]);
	out->burn_rate_valid =
		(out->burn_rate_deci != RADIANT_PROFILE_COMMON_INVALID_U16);
	out->calories = body[6];
	out->capabilities = (uint8_t)(body[7] & 0x0Fu);
	split_fe_state(body[7], &out->state, &out->lap_toggle);

	return 0;
}

/* ── Page 54 (0x36) FE Capabilities ─────────────────────────────────────── */

int radiant_profile_fec_encode_capabilities(const struct radiant_profile_fec_capabilities *in,
				    uint8_t *out)
{
	if (in == NULL || out == NULL) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_FEC_PAGE_CAPABILITIES;
	out[1] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[2] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[3] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[4] = RADIANT_PROFILE_COMMON_INVALID_U8;
	put_le16(&out[5], in->max_resistance_valid
				  ? in->max_resistance_n
				  : RADIANT_PROFILE_COMMON_INVALID_U16);
	out[7] = (uint8_t)(in->capabilities & 0x0Fu);

	return 0;
}

int radiant_profile_fec_decode_capabilities(const uint8_t *body,
				    struct radiant_profile_fec_capabilities *out)
{
	if (body == NULL || out == NULL) {
		return -EINVAL;
	}
	if (body[0] != RADIANT_PROFILE_FEC_PAGE_CAPABILITIES) {
		return -EINVAL;
	}

	out->max_resistance_n = get_le16(&body[5]);
	out->max_resistance_valid =
		(out->max_resistance_n != RADIANT_PROFILE_COMMON_INVALID_U16);
	out->capabilities = (uint8_t)(body[7] & 0x0Fu);

	return 0;
}

/* ── Page 71 (0x47) Command Status ──────────────────────────────────────── */

int radiant_profile_fec_encode_cmd_status(const struct radiant_profile_fec_cmd_status *in,
				  uint8_t *out)
{
	if (in == NULL || out == NULL) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_FEC_PAGE_CMD_STATUS;
	out[1] = in->last_command;
	out[2] = in->sequence;
	out[3] = in->status;
	/* Bytes [4..7] are the command's own [4..7], position for position -
	 * see the header. Re-packing them here is how page 51's grade ends up
	 * one byte out from where the controller reads it. */
	memcpy(&out[4], in->data, sizeof(in->data));

	return 0;
}

int radiant_profile_fec_decode_cmd_status(const uint8_t *body,
				  struct radiant_profile_fec_cmd_status *out)
{
	if (body == NULL || out == NULL) {
		return -EINVAL;
	}
	if (body[0] != RADIANT_PROFILE_FEC_PAGE_CMD_STATUS) {
		return -EINVAL;
	}

	out->last_command = body[1];
	out->sequence = body[2];
	out->status = body[3];
	memcpy(out->data, &body[4], sizeof(out->data));

	return 0;
}

/* ── The control pages, controller -> equipment ─────────────────────────── */

int radiant_profile_fec_decode_basic_resistance(
	const uint8_t *body, struct radiant_profile_fec_cmd_basic_resistance *out)
{
	if (body == NULL || out == NULL) {
		return -EINVAL;
	}
	if (body[0] != RADIANT_PROFILE_FEC_PAGE_BASIC_RESISTANCE) {
		return -EINVAL;
	}

	out->resistance_half_pct = body[7];
	return 0;
}

int radiant_profile_fec_decode_target_power(const uint8_t *body,
				    struct radiant_profile_fec_cmd_target_power *out)
{
	if (body == NULL || out == NULL) {
		return -EINVAL;
	}
	if (body[0] != RADIANT_PROFILE_FEC_PAGE_TARGET_POWER) {
		return -EINVAL;
	}

	out->power_quarter_w = get_le16(&body[6]);
	return 0;
}

int radiant_profile_fec_decode_wind_resistance(
	const uint8_t *body, struct radiant_profile_fec_cmd_wind_resistance *out)
{
	if (body == NULL || out == NULL) {
		return -EINVAL;
	}
	if (body[0] != RADIANT_PROFILE_FEC_PAGE_WIND_RESISTANCE) {
		return -EINVAL;
	}

	out->coefficient_centi = body[5];
	out->coefficient_valid = (body[5] != RADIANT_PROFILE_COMMON_INVALID_U8);

	/* Byte 6 is biased by +127, so 127 on the wire is a still day. The
	 * bias is removed HERE and the struct carries a plain signed km/h,
	 * because a biased number stored in a signed field is the shape that
	 * gets un-biased twice. */
	out->wind_speed_valid = (body[6] != RADIANT_PROFILE_COMMON_INVALID_U8);
	out->wind_speed_kph =
		(int16_t)((int16_t)body[6] - RADIANT_PROFILE_FEC_WIND_SPEED_BIAS);

	out->drafting_centi = body[7];
	out->drafting_valid = (body[7] != RADIANT_PROFILE_COMMON_INVALID_U8);

	return 0;
}

int radiant_profile_fec_encode_wind_resistance(
	const struct radiant_profile_fec_cmd_wind_resistance *in, uint8_t *out)
{
	int16_t kph;

	if (in == NULL || out == NULL) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_FEC_PAGE_WIND_RESISTANCE;
	out[1] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[2] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[3] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[4] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[5] = in->coefficient_valid ? in->coefficient_centi
				       : RADIANT_PROFILE_COMMON_INVALID_U8;

	/* +-127 after the bias, so 0..254 on the wire and 255 stays the
	 * sentinel. Clamped rather than wrapped: a wrapped +128 km/h tailwind
	 * would go out as a 127 km/h headwind. */
	kph = in->wind_speed_kph;
	if (kph < -RADIANT_PROFILE_FEC_WIND_SPEED_BIAS) {
		kph = -RADIANT_PROFILE_FEC_WIND_SPEED_BIAS;
	} else if (kph > RADIANT_PROFILE_FEC_WIND_SPEED_BIAS) {
		kph = RADIANT_PROFILE_FEC_WIND_SPEED_BIAS;
	}
	out[6] = in->wind_speed_valid
			 ? (uint8_t)(kph + RADIANT_PROFILE_FEC_WIND_SPEED_BIAS)
			 : RADIANT_PROFILE_COMMON_INVALID_U8;

	out[7] = in->drafting_valid ? in->drafting_centi
				    : RADIANT_PROFILE_COMMON_INVALID_U8;
	return 0;
}

int radiant_profile_fec_decode_track_resistance(
	const uint8_t *body, struct radiant_profile_fec_cmd_track_resistance *out)
{
	if (body == NULL || out == NULL) {
		return -EINVAL;
	}
	if (body[0] != RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE) {
		return -EINVAL;
	}

	out->grade_centi_pct =
		radiant_profile_fec_grade_to_centi_pct(get_le16(&body[5]),
					       &out->grade_valid);

	/* Decoded and NOT to be acted on by a treadmill (SS8.8.4.2, p.59).
	 * Present so the page 71 echo can carry it back unchanged and so that
	 * its absence is not read as an oversight. */
	out->rolling_resistance = body[7];
	out->rolling_resistance_valid = (body[7] != RADIANT_PROFILE_COMMON_INVALID_U8);

	return 0;
}

int radiant_profile_fec_encode_track_resistance(
	const struct radiant_profile_fec_cmd_track_resistance *in, uint8_t *out)
{
	if (in == NULL || out == NULL) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE;
	out[1] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[2] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[3] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[4] = RADIANT_PROFILE_COMMON_INVALID_U8;
	put_le16(&out[5], in->grade_valid
				  ? radiant_profile_fec_centi_pct_to_grade(
					    in->grade_centi_pct)
				  : RADIANT_PROFILE_FEC_GRADE_INVALID);
	out[7] = in->rolling_resistance_valid ? in->rolling_resistance
					      : RADIANT_PROFILE_COMMON_INVALID_U8;
	return 0;
}

int radiant_profile_fec_decode_user_config(const uint8_t *body,
				   struct radiant_profile_fec_cmd_user_config *out)
{
	if (body == NULL || out == NULL) {
		return -EINVAL;
	}
	if (body[0] != RADIANT_PROFILE_FEC_PAGE_USER_CONFIG) {
		return -EINVAL;
	}

	out->user_weight_10g = get_le16(&body[1]);
	out->user_weight_valid =
		(out->user_weight_10g != RADIANT_PROFILE_COMMON_INVALID_U16);

	/* Byte 4's LOW nibble is the wheel offset and its HIGH nibble the
	 * bottom four bits of the bike weight, whose top eight are byte 5.
	 * The weight is split across the nibble boundary, so it is assembled
	 * here and nowhere else. */
	out->wheel_offset_mm = (uint8_t)(body[4] & 0x0Fu);
	out->wheel_offset_valid =
		(out->wheel_offset_mm != RADIANT_PROFILE_FEC_WHEEL_OFFSET_INVALID);

	out->bike_weight_50g = (uint16_t)(((uint16_t)body[4] >> 4) |
					  ((uint16_t)body[5] << 4));
	out->bike_weight_valid =
		(out->bike_weight_50g != RADIANT_PROFILE_FEC_BIKE_WEIGHT_INVALID);

	out->wheel_diameter_cm = body[6];
	out->wheel_diameter_valid =
		(body[6] != RADIANT_PROFILE_FEC_WHEEL_DIAM_INVALID);

	/* Zero, not 0xFF, is this field's sentinel. */
	out->gear_ratio = body[7];
	out->gear_ratio_valid = (body[7] != RADIANT_PROFILE_FEC_GEAR_RATIO_INVALID);

	return 0;
}

int radiant_profile_fec_encode_user_config(
	const struct radiant_profile_fec_cmd_user_config *in, uint8_t *out)
{
	uint16_t bike;
	uint8_t  offset;

	if (in == NULL || out == NULL) {
		return -EINVAL;
	}

	bike = in->bike_weight_valid ? in->bike_weight_50g
				     : RADIANT_PROFILE_FEC_BIKE_WEIGHT_INVALID;
	offset = in->wheel_offset_valid ? in->wheel_offset_mm
					: RADIANT_PROFILE_FEC_WHEEL_OFFSET_INVALID;
	/* Masking either into its field would send a different, plausible
	 * number. A valid value equal to the sentinel is refused for the
	 * same reason. */
	if (bike > RADIANT_PROFILE_FEC_BIKE_WEIGHT_INVALID ||
	    offset > RADIANT_PROFILE_FEC_WHEEL_OFFSET_INVALID ||
	    (in->bike_weight_valid && bike == RADIANT_PROFILE_FEC_BIKE_WEIGHT_INVALID) ||
	    (in->wheel_offset_valid &&
	     offset == RADIANT_PROFILE_FEC_WHEEL_OFFSET_INVALID)) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_FEC_PAGE_USER_CONFIG;
	put_le16(&out[1], in->user_weight_valid ? in->user_weight_10g
						: RADIANT_PROFILE_COMMON_INVALID_U16);
	out[3] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[4] = (uint8_t)((offset & 0x0Fu) | (uint8_t)((bike & 0x0Fu) << 4));
	out[5] = (uint8_t)((bike >> 4) & 0xFFu);
	out[6] = in->wheel_diameter_valid ? in->wheel_diameter_cm
					  : RADIANT_PROFILE_FEC_WHEEL_DIAM_INVALID;
	out[7] = in->gear_ratio_valid ? in->gear_ratio
				      : RADIANT_PROFILE_FEC_GEAR_RATIO_INVALID;
	return 0;
}

int radiant_profile_fec_decode_request(const uint8_t *body,
			       struct radiant_profile_fec_cmd_request *out)
{
	if (body == NULL || out == NULL) {
		return -EINVAL;
	}
	if (body[0] != RADIANT_PROFILE_FEC_PAGE_REQUEST) {
		return -EINVAL;
	}

	out->acknowledged = ((body[5] & 0x80u) != 0u);
	out->tx_count = (uint8_t)(body[5] & 0x7Fu);
	out->page = body[6];
	out->command_type = body[7];

	return 0;
}

/* ---------------------------------------------------------------------------
 * The master
 * ---------------------------------------------------------------------------
 */

static int fec_common_80(struct radiant_profile_fec_tx *tx, uint8_t *body)
{
	return radiant_profile_common_80(&tx->cfg.id, body);
}

static int fec_common_81(struct radiant_profile_fec_tx *tx, uint8_t *body)
{
	return radiant_profile_common_81(&tx->cfg.id, body);
}

/* True when this group is the one whose slots 3 and 4 carry the common pair.
 * Every 13th group is every 65 messages, which is inside SS10.1's 66. */
static bool fec_common_group(const struct radiant_profile_fec_tx *tx)
{
	return (tx->group % RADIANT_PROFILE_FEC_TX_COMMON_GROUP) ==
	       (RADIANT_PROFILE_FEC_TX_COMMON_GROUP - 1u);
}

/*
 * The client seam, and the ONLY thing it is used for: the common-page pair.
 *
 * radiant_profile_sched.c places pages 80 and 81 at messages 119 and 120 of a
 * 121-message cycle, which is the certified cadence for the device types that
 * plan owns. FE-C's is 66, hard-coded nowhere in that engine and not
 * expressible through it, so this profile leaves cfg.common_80/81 NULL and
 * takes the two slots itself. See radiant_profile_fec_tx.h's interleave block.
 *
 * `m` is the engine's own message index and is deliberately unused: the
 * schedule is keyed on this profile's five-message group, which the engine
 * knows nothing about.
 */
static bool fec_claim(uint32_t m, uint8_t *body, void *user)
{
	struct radiant_profile_fec_tx *tx = (struct radiant_profile_fec_tx *)user;

	(void)m;

	if (tx == NULL || !fec_common_group(tx)) {
		return false;
	}

	if (tx->group_slot == 3u) {
		return fec_common_80(tx, body) == 0;
	}
	if (tx->group_slot == 4u) {
		return fec_common_81(tx, body) == 0;
	}
	return false;
}

/* One page, by number, for the on-request path and for the rotation. */
static int fec_encode_page(struct radiant_profile_fec_tx *tx, uint8_t page,
			   uint8_t *body)
{
	switch (page) {
	case RADIANT_PROFILE_FEC_PAGE_GENERAL:
		return radiant_profile_fec_encode_general(&tx->general, body);
	case RADIANT_PROFILE_FEC_PAGE_SETTINGS:
		return radiant_profile_fec_encode_settings(&tx->settings, body);
	case RADIANT_PROFILE_FEC_PAGE_METABOLIC:
		return radiant_profile_fec_encode_metabolic(&tx->metabolic, body);
	case RADIANT_PROFILE_FEC_PAGE_TREADMILL:
		return radiant_profile_fec_encode_treadmill(&tx->treadmill, body);
	case RADIANT_PROFILE_FEC_PAGE_TRAINER:
		return radiant_profile_fec_encode_trainer(&tx->trainer, body);
	case RADIANT_PROFILE_FEC_PAGE_WIND_RESISTANCE:
		return radiant_profile_fec_encode_wind_resistance(&tx->wind, body);
	case RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE:
		return radiant_profile_fec_encode_track_resistance(&tx->track, body);
	case RADIANT_PROFILE_FEC_PAGE_CAPABILITIES:
		return radiant_profile_fec_encode_capabilities(&tx->cfg.caps, body);
	case RADIANT_PROFILE_FEC_PAGE_USER_CONFIG:
		return radiant_profile_fec_encode_user_config(&tx->user, body);
	case RADIANT_PROFILE_FEC_PAGE_CMD_STATUS:
		return radiant_profile_fec_encode_cmd_status(&tx->status, body);
	case RADIANT_PROFILE_COMMON_PAGE_80:
		return fec_common_80(tx, body);
	case RADIANT_PROFILE_COMMON_PAGE_81:
		return fec_common_81(tx, body);
	default:
		return -EINVAL;
	}
}

/* Slots 2 and 3. Anything that is not a trainer keeps page 19, so a treadmill
 * built against this file is byte-identical to one built before the trainer
 * page existed. */
static uint8_t fec_specific_page(const struct radiant_profile_fec_tx *tx)
{
	return (tx->cfg.equipment_type == RADIANT_PROFILE_FEC_TYPE_TRAINER)
		       ? RADIANT_PROFILE_FEC_PAGE_TRAINER
		       : RADIANT_PROFILE_FEC_PAGE_TREADMILL;
}

/* With only the two FE-C reply classes eligible, give a tie to the class
 * whose previous turn was earlier. */
static bool fec_slot3_choose_status(const struct radiant_profile_fec_tx *tx)
{
	return tx->status_pending &&
	       (tx->on_request_left == 0u || !tx->slot3_last_reply_was_status);
}

static int fec_slot3_reply(struct radiant_profile_fec_tx *tx, uint8_t *body,
			   bool status)
{
	uint8_t page = status ? RADIANT_PROFILE_FEC_PAGE_CMD_STATUS : tx->on_request_page;
	int rc = fec_encode_page(tx, page, body);

	if (rc == 0) {
		if (status) {
			tx->status_pending = false;
		} else {
			tx->on_request_left--;
		}
		tx->slot3_last_reply_was_status = status;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		if (tx->have_ext) {
			tx->slot3_last = status ? RADIANT_PROFILE_FEC_TX_CLASS_STATUS
						: RADIANT_PROFILE_FEC_TX_CLASS_REQUEST;
		}
#endif
	}
	return rc;
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
/*
 * Slot 3 shared between page 71, the on-request page and the provenance
 * client: docs/radiant-provenance-spec.md 12.3.11, F1 to F5. Called only for an
 * AVAILABLE slot 3 (group slot 3 of a group that is not the common-page group:
 * fec_claim() takes the common group's slot 3 for page 80 before the rotation
 * is asked), which is F1 by construction.
 *
 *   F2  The client is asked first, so this slot knows whether provenance is
 *       pending. When it is not (claim() false, or a body this seam refuses),
 *       the slot uses the same two-way arbitration as with no client.
 *   F3  When it is, the slot goes to the first pending class after the one
 *       that took the previous available slot 3, cyclically page 71,
 *       on-request, provenance. A slot 3 nobody took (the equipment page)
 *       leaves that pointer where it was (12.3.11 F3).
 *
 * F4 and F5 follow from F3 (the proofs are in 12.3.11). claim() is a PEEK:
 * the client learns whether its page went out only through sent(), which is
 * called exactly once for every claim() that returned true - false at once
 * here when another class took the slot or the body was refused, otherwise
 * from radiant_profile_fec_tx_result() or the next radiant_profile_fec_tx_next().
 *
 * *handled false means no class has anything pending and the caller falls
 * through to the equipment page. Otherwise the return value is the slot's.
 */
static int fec_slot3_shared(struct radiant_profile_fec_tx *tx, uint8_t *body,
			    bool *handled)
{
	uint8_t claimed[8];
	bool    pending[RADIANT_PROFILE_FEC_TX_CLASSES];
	bool    prov;
	uint8_t take = RADIANT_PROFILE_FEC_TX_CLASSES;

	pending[RADIANT_PROFILE_FEC_TX_CLASS_STATUS] = tx->status_pending;
	pending[RADIANT_PROFILE_FEC_TX_CLASS_REQUEST] = (tx->on_request_left != 0u);

	prov = tx->ext.claim(claimed, tx->ext.user);
	if (prov && claimed[0] < RADIANT_PROFILE_FEC_TX_EXT_PAGE_FIRST) {
		/* 12.3.11 F3: never a page a legacy receiver would
		 * read as FE-C data, a common page or a command status; the
		 * slot is chosen as if the client had nothing. */
		tx->ext.sent(claimed, false, tx->ext.user);
		prov = false;
	}
	pending[RADIANT_PROFILE_FEC_TX_CLASS_EXT] = prov;

	if (!prov) {
		/* F2: the provenance-off order. */
		if (fec_slot3_choose_status(tx)) {
			take = RADIANT_PROFILE_FEC_TX_CLASS_STATUS;
		} else if (pending[RADIANT_PROFILE_FEC_TX_CLASS_REQUEST]) {
			take = RADIANT_PROFILE_FEC_TX_CLASS_REQUEST;
		}
	} else {
		/* F3: round robin from the class after the last taker
		 * (the pointer rules are 12.3.11 F3's). */
		for (uint8_t k = 1u; k <= RADIANT_PROFILE_FEC_TX_CLASSES; k++) {
			uint8_t c = (uint8_t)((tx->slot3_last + k) %
					      RADIANT_PROFILE_FEC_TX_CLASSES);

			if (pending[c]) {
				take = c;
				break;
			}
		}
		if (take != RADIANT_PROFILE_FEC_TX_CLASS_EXT) {
			/* Not provenance's turn: its page stays pending. */
			tx->ext.sent(claimed, false, tx->ext.user);
		}
	}

	switch (take) {
	case RADIANT_PROFILE_FEC_TX_CLASS_STATUS:
		*handled = true;
		return fec_slot3_reply(tx, body, true);

	case RADIANT_PROFILE_FEC_TX_CLASS_REQUEST:
		*handled = true;
		return fec_slot3_reply(tx, body, false);

	case RADIANT_PROFILE_FEC_TX_CLASS_EXT:
		*handled = true;
		memcpy(body, claimed, sizeof(claimed));
		memcpy(tx->ext_body, claimed, sizeof(claimed));
		/* Kept only for a slot the engine then declines, which puts
		 * nothing on the air (radiant_profile_fec_tx_next()). */
		tx->slot3_before_ext = tx->slot3_last;
		tx->slot3_last = RADIANT_PROFILE_FEC_TX_CLASS_EXT;
		tx->ext_staged = true;
		return 0;

	default:
		*handled = false;
		return 0;
	}
}

/* The open slot's verdict reaches the client: exactly once per slot that
 * carried its page, and never for a client removed in between. */
static void fec_ext_settle(struct radiant_profile_fec_tx *tx, bool transmitted)
{
	bool notify = tx->slot_notify;

	if (!tx->slot_open) {
		return;
	}
	tx->slot_open = false;
	if (!tx->slot_ext) {
		return;
	}
	tx->slot_ext = false;
	tx->slot_notify = false;
	/* 12.3.11 F3: a refused provenance page stays pending; a refused
	 * page 71 or on-request page is handled as with provenance off
	 * (nothing here touches either).
	 *
	 * A refused write still costs provenance its TURN: the radio repeats
	 * its old buffer, so the message goes out and counts toward page 71's
	 * F4 wait, and handing the turn back would let refusals hold page 71
	 * off indefinitely. It costs it nothing else: sent(false) leaves the
	 * page the client's to send at its next turn. */
	if (notify && tx->have_ext) {
		tx->ext.sent(tx->ext_body, transmitted, tx->ext.user);
	}
}
#endif /* CONFIG_RADIANT_SEC_PROVENANCE */

/*
 * One data slot.
 *
 * `page` (what the engine's rotation offered) is ignored, exactly as
 * radiant_profile_hr.c ignores it and for the same reason: this profile's rotation is
 * not round-robin over a page list, it is SS10.1's five-message group, and the
 * engine has no way to express that. The rotation array exists only because
 * radiant_profile_sched_init() refuses a descriptor-less family with no pages at all.
 *
 * THE PRE-EMPTION RULE, WHICH IS WHERE THE INTERLEAVE WOULD OTHERWISE BREAK.
 * Page 71 and an on-request page take SLOT 3 ONLY, never 0, 1, 2 or 4:
 *   - slots 0 and 1 are page 16 and losing one breaks "twice consecutively";
 *   - slot 2 is the page 19 that survives when slot 3 is taken, so page 19's
 *     "at least once every 5 messages" holds no matter what pre-empts;
 *   - slot 4 is the pages 17/18 budget, which is 20 messages and already
 *     spends 10 of them.
 * A lone pending reply takes the next available slot 3. Under contention,
 * each FE-C reply class gets a turn within two available slots (three when
 * provenance is pending). In a common group slot 3 carries page 80.
 *
 * With CONFIG_RADIANT_SEC_PROVENANCE and a client attached
 * (radiant_profile_fec_tx_set_ext()), provenance is a third class on the same
 * slot 3 and nowhere else: fec_slot3_shared().
 */
static int fec_data_page(uint8_t page, uint8_t counter, uint8_t *body,
			 void *user)
{
	struct radiant_profile_fec_tx *tx = (struct radiant_profile_fec_tx *)user;

	(void)page;
	/* FE-C pages carry no envelope event counter. Page 25's update event
	 * count is the trainer's own, advanced by the node once per update
	 * through radiant_profile_fec_tx_set_trainer(), not once per message. */
	(void)counter;

	if (tx == NULL) {
		return -EINVAL;
	}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/* With a provenance client attached, slot 3 is shared three ways
	 * (fec_slot3_shared()); with none, use the two FE-C classes below. */
	if (tx->group_slot == 3u && tx->have_ext) {
		bool handled = false;
		int  rc = fec_slot3_shared(tx, body, &handled);

		if (handled) {
			return rc;
		}
		/* No class has anything pending: the equipment page, below. */
	} else
#endif
	if (tx->group_slot == 3u) {
		if (fec_slot3_choose_status(tx)) {
			return fec_slot3_reply(tx, body, true);
		}
		if (tx->on_request_left != 0u) {
			return fec_slot3_reply(tx, body, false);
		}
	}

	switch (tx->group_slot) {
	case 0u:
	case 1u:
		return fec_encode_page(tx, RADIANT_PROFILE_FEC_PAGE_GENERAL, body);
	case 2u:
	case 3u:
		return fec_encode_page(tx, fec_specific_page(tx), body);
	default:
		break;
	}

	/* Slot 4: the settings budget. The alternation advances only when a
	 * settings page actually goes out, so a displaced slot delays the
	 * sequence rather than skipping a page - which is what keeps page 17's
	 * 20-message budget met when a common group intervenes. */
	if (tx->cfg.metabolic && tx->settings_slot_is_metabolic) {
		int rc = fec_encode_page(tx, RADIANT_PROFILE_FEC_PAGE_METABOLIC, body);

		if (rc == 0) {
			tx->settings_slot_is_metabolic = false;
		}
		return rc;
	}

	{
		int rc = fec_encode_page(tx, RADIANT_PROFILE_FEC_PAGE_SETTINGS, body);

		if (rc == 0) {
			tx->settings_slot_is_metabolic = tx->cfg.metabolic;
		}
		return rc;
	}
}

int radiant_profile_fec_tx_init(struct radiant_profile_fec_tx *tx,
			const struct radiant_profile_fec_tx_cfg *cfg)
{
	struct radiant_profile_sched_cfg    sched_cfg;
	struct radiant_profile_sched_client client;
	int                         rc;

	if (tx == NULL || cfg == NULL) {
		return -EINVAL;
	}

	memset(tx, 0, sizeof(*tx));
	tx->cfg = *cfg;
	tx->rotation[0] = RADIANT_PROFILE_FEC_PAGE_GENERAL;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/* As if provenance took the last slot 3, so the first round robin
	 * starts at page 71. */
	tx->slot3_last = RADIANT_PROFILE_FEC_TX_CLASS_EXT;
#endif

	/* A master that has answered nothing yet still owes a well-formed page
	 * 71 if one is requested, so the status starts at the document's
	 * "uninitialised" rather than at a zeroed "pass". */
	tx->status.last_command = RADIANT_PROFILE_FEC_CMD_NONE;
	tx->status.sequence = RADIANT_PROFILE_FEC_CMD_NO_SEQ;
	tx->status.status = RADIANT_PROFILE_FEC_CMD_STATUS_UNINITIALISED;
	memset(tx->status.data, RADIANT_PROFILE_COMMON_INVALID_U8,
	       sizeof(tx->status.data));

	/* The three pages the node has not filled in yet must still encode to
	 * something legal, so every field starts at its own invalid value
	 * rather than at zero - a zeroed page 16 is a treadmill reporting
	 * 0.000 m/s and 0 bpm as measurements. */
	tx->general.equipment_type = cfg->equipment_type;
	tx->general.state = RADIANT_PROFILE_FEC_STATE_READY;
	tx->settings.state = RADIANT_PROFILE_FEC_STATE_READY;
	tx->treadmill.state = RADIANT_PROFILE_FEC_STATE_READY;
	tx->trainer.state = RADIANT_PROFILE_FEC_STATE_READY;
	tx->metabolic.state = RADIANT_PROFILE_FEC_STATE_READY;
	/* memset left the _valid flags false, so pages 50 and 51 requested
	 * before the node sets anything echo the "use default" sentinels
	 * rather than a zero grade and a zero drag coefficient. */

	memset(&sched_cfg, 0, sizeof(sched_cfg));
	sched_cfg.desc = NULL; /* an ANT+ compatibility type announces no schema */
	sched_cfg.pages = tx->rotation;
	sched_cfg.n_pages = (uint8_t)sizeof(tx->rotation);
	sched_cfg.data_page = fec_data_page;
	/* NULL on purpose - see fec_claim(). The engine's 119/120-of-121
	 * placement is the wrong cadence for this profile and there is no way
	 * to retune it, so the pair rides the client seam instead. */
	sched_cfg.common_80 = NULL;
	sched_cfg.common_81 = NULL;
	sched_cfg.common_82 = NULL;
	sched_cfg.user = tx;

	rc = radiant_profile_sched_init(&tx->sched, &sched_cfg);
	if (rc != 0) {
		return rc;
	}

	client.claim = fec_claim;
	client.user = tx;
	return radiant_profile_sched_set_client(&tx->sched, &client);
}

void radiant_profile_fec_tx_set_general(struct radiant_profile_fec_tx *tx,
				const struct radiant_profile_fec_general *g)
{
	if (tx != NULL && g != NULL) {
		tx->general = *g;
	}
}

/*
 * The incline is CLAMPED here and REFUSED by the encoder, and the asymmetry is
 * deliberate. radiant_profile_fec_encode_settings() is a page codec and an
 * out-of-range field is a caller bug worth an -EINVAL. This setter feeds a
 * running master, where an -EINVAL two layers down turns into a slot the
 * scheduler declines - and because radiant_profile_fec_tx_next() advances the group
 * only on a message that actually went out, a permanently failing slot 4 would
 * wedge the whole five-message group on that slot and stop the node
 * transmitting anything at all. Clamping is the failure a receiver can see.
 */
void radiant_profile_fec_tx_set_settings(struct radiant_profile_fec_tx *tx,
				 const struct radiant_profile_fec_settings *s)
{
	if (tx == NULL || s == NULL) {
		return;
	}

	tx->settings = *s;
	if (tx->settings.incline_centi_pct < RADIANT_PROFILE_FEC_INCLINE_MIN_CENTI_PCT) {
		tx->settings.incline_centi_pct = RADIANT_PROFILE_FEC_INCLINE_MIN_CENTI_PCT;
	} else if (tx->settings.incline_centi_pct >
		   RADIANT_PROFILE_FEC_INCLINE_MAX_CENTI_PCT) {
		tx->settings.incline_centi_pct = RADIANT_PROFILE_FEC_INCLINE_MAX_CENTI_PCT;
	}
}

void radiant_profile_fec_tx_set_treadmill(struct radiant_profile_fec_tx *tx,
				  const struct radiant_profile_fec_treadmill *t)
{
	if (tx != NULL && t != NULL) {
		tx->treadmill = *t;
	}
}

void radiant_profile_fec_tx_set_metabolic(struct radiant_profile_fec_tx *tx,
				  const struct radiant_profile_fec_metabolic *m)
{
	if (tx != NULL && m != NULL) {
		tx->metabolic = *m;
	}
}

void radiant_profile_fec_tx_set_trainer(struct radiant_profile_fec_tx *tx,
				const struct radiant_profile_fec_trainer *t)
{
	if (tx != NULL && t != NULL) {
		tx->trainer = *t;
	}
}

void radiant_profile_fec_tx_set_wind(struct radiant_profile_fec_tx *tx,
			     const struct radiant_profile_fec_cmd_wind_resistance *w)
{
	if (tx != NULL && w != NULL) {
		tx->wind = *w;
	}
}

void radiant_profile_fec_tx_set_track(struct radiant_profile_fec_tx *tx,
			      const struct radiant_profile_fec_cmd_track_resistance *t)
{
	if (tx != NULL && t != NULL) {
		tx->track = *t;
	}
}

/*
 * Page 55 is echoed on request, so it must always encode: a field that cannot
 * be represented (a bike weight or wheel offset at or past its sentinel) is
 * reported invalid here rather than left to make the encoder refuse - a
 * refused slot 3 would wedge the five-message group (see the settings setter).
 */
void radiant_profile_fec_tx_set_user(struct radiant_profile_fec_tx *tx,
				     const struct radiant_profile_fec_cmd_user_config *u)
{
	if (tx == NULL || u == NULL) {
		return;
	}

	tx->user = *u;
	tx->user_set = true;
	if (tx->user.bike_weight_50g >= RADIANT_PROFILE_FEC_BIKE_WEIGHT_INVALID) {
		tx->user.bike_weight_valid = false;
	}
	if (tx->user.wheel_offset_mm >= RADIANT_PROFILE_FEC_WHEEL_OFFSET_INVALID) {
		tx->user.wheel_offset_valid = false;
	}
}

void radiant_profile_fec_tx_command_answered(struct radiant_profile_fec_tx *tx,
				     uint8_t command_page, uint8_t sequence,
				     uint8_t status, const uint8_t *data4)
{
	if (tx == NULL) {
		return;
	}

	tx->status.last_command = command_page;
	tx->status.sequence = sequence;
	tx->status.status = status;
	if (data4 != NULL) {
		memcpy(tx->status.data, data4, sizeof(tx->status.data));
	} else {
		memset(tx->status.data, RADIANT_PROFILE_COMMON_INVALID_U8,
		       sizeof(tx->status.data));
	}
	tx->status_pending = true;
}

int radiant_profile_fec_tx_request(struct radiant_profile_fec_tx *tx, uint8_t page,
			   uint8_t count)
{
	if (tx == NULL) {
		return -EINVAL;
	}

	switch (page) {
	case RADIANT_PROFILE_FEC_PAGE_SETTINGS:
	case RADIANT_PROFILE_FEC_PAGE_WIND_RESISTANCE:
	case RADIANT_PROFILE_FEC_PAGE_TRACK_RESISTANCE:
	case RADIANT_PROFILE_FEC_PAGE_CAPABILITIES:
	case RADIANT_PROFILE_FEC_PAGE_CMD_STATUS:
	case RADIANT_PROFILE_COMMON_PAGE_80:
	case RADIANT_PROFILE_COMMON_PAGE_81:
		break;
	case RADIANT_PROFILE_FEC_PAGE_USER_CONFIG:
		/* Only for a node that keeps a user configuration and says so:
		 * a page 55 of nothing but sentinels would claim a capability
		 * the node does not have. Unchanged (-ENOTSUP) for the nodes
		 * that never call radiant_profile_fec_tx_set_user(). */
		if (!tx->user_set) {
			return -ENOTSUP;
		}
		break;
	default:
		/* Everything else is in the rotation or is not a page this
		 * master has, and asking for it is answered by waiting - the
		 * Common Pages document's "the master will not respond at all"
		 * (Rev 3.1 SS6.2). Page 17 is the exception above, by
		 * SS10.1.3.1. A page 70 is NOT a control page, so the caller
		 * must not answer this with a page 71 either (SS8.12.3.1). */
		return -ENOTSUP;
	}

	/* ONE on-request slot: a second request before the first has been
	 * served replaces it (radiant_profile_fec_tx.h). */
	tx->on_request_page = page;
	tx->on_request_left = (count == 0u) ? 1u : count;
	return 0;
}

int radiant_profile_fec_tx_handle_request(struct radiant_profile_fec_tx *tx,
					  const uint8_t *body)
{
	struct radiant_profile_fec_cmd_request req;
	uint8_t                                count;

	if (tx == NULL || body == NULL) {
		return -EINVAL;
	}
	if (radiant_profile_fec_decode_request(body, &req) != 0) {
		return -EINVAL;
	}
	/* Command type 1 only. 2 (ANT-FS session) and 3 (from slave) are not
	 * this master's to serve, and 4 (a data page set) defines no set for
	 * FE-C. */
	if (req.command_type != RADIANT_PROFILE_FEC_REQUEST_CMD_DATA_PAGE) {
		return -ENOTSUP;
	}

	/*
	 * BYTE 5. Common Pages Rev 3.1 SS6.2.3: bits 0-6 are the count, bit 7
	 * asks for acknowledged messages "if possible", 0x80 means "until a
	 * successful acknowledge" and 0x00 is invalid.
	 *
	 * FE-C MAKES THE ACKNOWLEDGED REPLY IMPOSSIBLE, so bit 7 is honoured
	 * as the profile defines it: Fitness Equipment Rev 5.0 SS10.3
	 * [MD_0006], "ANT+ fitness equipment shall only send broadcast
	 * messages ... and shall never send acknowledged or burst messages",
	 * and SS8.12.3 [MD_FEC_001] again for page 71 specifically. SS6.2.3
	 * anticipates exactly this ("prohibited in most ANT+ device
	 * profiles"). So the reply is broadcast, the requested number of
	 * times; and 0x80, whose "until acknowledged" a broadcast can never
	 * satisfy, sends RADIANT_PROFILE_FEC_TX_REQUEST_UNTIL_ACK_COUNT copies.
	 */
	count = req.tx_count;
	if (count == 0u) {
		if (!req.acknowledged) {
			return -EINVAL; /* 0x00, reserved as invalid */
		}
		count = RADIANT_PROFILE_FEC_TX_REQUEST_UNTIL_ACK_COUNT;
	}

	return radiant_profile_fec_tx_request(tx, req.page, count);
}

enum radiant_profile_slot_kind radiant_profile_fec_tx_next(struct radiant_profile_fec_tx *tx,
					   uint8_t *body)
{
	enum radiant_profile_slot_kind kind;

	if (tx == NULL || body == NULL) {
		return RADIANT_PROFILE_SLOT_IDLE;
	}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	if (tx->in_ext) {
		/* From inside claim() or sent(): no nested slot. */
		return RADIANT_PROFILE_SLOT_IDLE;
	}
	tx->in_ext = true;
	/* The caller reported nothing for the last slot: its bytes may be on
	 * the air, so it counts as transmitted. */
	fec_ext_settle(tx, true);
	tx->ext_staged = false;
#endif

	kind = radiant_profile_sched_next(&tx->sched, body);

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	if (kind != RADIANT_PROFILE_SLOT_IDLE) {
		tx->slot_open = true;
		tx->slot_ext = tx->ext_staged;
		tx->slot_notify = tx->ext_staged;
	} else if (tx->ext_staged) {
		/* Unreachable today (a staged page is a slot the engine
		 * returns as DATA), kept so the exactly-once rule cannot
		 * silently break: the page did not go out. */
		tx->slot3_last = tx->slot3_before_ext;
		tx->ext.sent(tx->ext_body, false, tx->ext.user);
	}
	tx->ext_staged = false;
	tx->in_ext = false;
#endif

	/* The common pair comes back as a CLIENT slot because that is the seam
	 * it rode. Translating here rather than leaving it to the caller keeps
	 * "how many common pages went out" answerable by anybody holding the
	 * return value, which is what a coexistence run counts. */
	if (kind == RADIANT_PROFILE_SLOT_CLIENT) {
		kind = (body[0] == RADIANT_PROFILE_COMMON_PAGE_80)
			       ? RADIANT_PROFILE_SLOT_COMMON_80
			       : RADIANT_PROFILE_SLOT_COMMON_81;
	}

	if (kind != RADIANT_PROFILE_SLOT_IDLE) {
		tx->messages++;
		tx->group_slot++;
		if (tx->group_slot >= RADIANT_PROFILE_FEC_TX_GROUP_SLOTS) {
			tx->group_slot = 0u;
			tx->group++;
		}
	}

	return kind;
}

uint32_t radiant_profile_fec_tx_messages(const struct radiant_profile_fec_tx *tx)
{
	return (tx == NULL) ? 0u : tx->messages;
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
int radiant_profile_fec_tx_set_ext(struct radiant_profile_fec_tx *tx,
				   const struct radiant_profile_fec_tx_ext *ext)
{
	if (tx == NULL) {
		return -EINVAL;
	}
	if (tx->in_ext) {
		return -EBUSY;
	}
	if (ext == NULL) {
		/* A slot the old client still has open is settled without
		 * telling it: it asked to be removed. The F3 pointer is kept
		 * (any value keeps F4 and F5). */
		tx->slot_notify = false;
		tx->have_ext = false;
		memset(&tx->ext, 0, sizeof(tx->ext));
		return 0;
	}
	if (ext->claim == NULL || ext->sent == NULL) {
		return -EINVAL;
	}
	if (tx->have_ext) {
		return -EBUSY;
	}
	tx->ext = *ext;
	tx->have_ext = true;
	return 0;
}

void radiant_profile_fec_tx_result(struct radiant_profile_fec_tx *tx,
				   bool transmitted)
{
	if (tx == NULL || tx->in_ext) {
		return;
	}
	tx->in_ext = true;
	fec_ext_settle(tx, transmitted);
	tx->in_ext = false;
}
#endif /* CONFIG_RADIANT_SEC_PROVENANCE */
