/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_decode.c - the SIG fitness measurement decoders, pure
 * functions: no kernel, no Bluetooth host. Compiled into an image by
 * CONFIG_RADIANT_BLE_DECODE and, unmodified, by radiant/tests/ble_decode on
 * native_sim. See <radiant/radiant_ble_decode.h>.
 *
 * Every read goes through the cursor below, which refuses a field the
 * remaining bytes cannot hold and latches the failure; each decoder checks
 * the latch once at the end. Nothing here indexes `buf` directly.
 */

#include <errno.h>
#include <string.h>

#include <radiant/radiant_ble_decode.h>

struct cursor {
	const uint8_t *buf;
	size_t len;
	size_t off;
	bool short_read;
};

/* The next n bytes, or NULL (and the latch set) when fewer remain. */
static const uint8_t *take(struct cursor *c, size_t n)
{
	const uint8_t *p;

	if (c->short_read || n > c->len - c->off) {
		c->short_read = true;
		return NULL;
	}
	p = &c->buf[c->off];
	c->off += n;
	return p;
}

static uint8_t get_u8(struct cursor *c)
{
	const uint8_t *p = take(c, 1u);

	return (p != NULL) ? p[0] : 0u;
}

static uint16_t get_u16(struct cursor *c)
{
	const uint8_t *p = take(c, 2u);

	return (p != NULL) ? (uint16_t)(p[0] | ((uint16_t)p[1] << 8)) : 0u;
}

static int16_t get_s16(struct cursor *c)
{
	return (int16_t)get_u16(c);
}

static uint32_t get_u24(struct cursor *c)
{
	const uint8_t *p = take(c, 3u);

	return (p != NULL) ? ((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
			      ((uint32_t)p[2] << 16))
			   : 0u;
}

static uint32_t get_u32(struct cursor *c)
{
	const uint8_t *p = take(c, 4u);

	return (p != NULL) ? ((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
			      ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24))
			   : 0u;
}

/* The decoders' common ending: the byte count, or -EMSGSIZE (and *out
 * zeroed again, so no has_* survives a failed decode). */
static int finish(const struct cursor *c, void *out, size_t out_size)
{
	if (c->short_read) {
		memset(out, 0, out_size);
		return -EMSGSIZE;
	}
	return (int)c->off;
}

/* ── HRS ─────────────────────────────────────────────────────────────────── */

int radiant_ble_decode_hrs(const uint8_t *buf, size_t len,
			   struct radiant_ble_dec_hrs *out)
{
	struct cursor c = { .buf = buf, .len = len };
	size_t rest;

	if (out == NULL) {
		return -EINVAL;
	}
	memset(out, 0, sizeof(*out));
	if (buf == NULL) {
		return -EINVAL;
	}

	out->flags = get_u8(&c);
	out->bpm_uint16 = (out->flags & RADIANT_BLE_DEC_HRS_UINT16) != 0u;
	out->bpm = out->bpm_uint16 ? get_u16(&c) : get_u8(&c);
	out->contact_supported = (out->flags & RADIANT_BLE_DEC_HRS_CONTACT_SUPP) != 0u;
	out->contact_detected = out->contact_supported &&
				(out->flags & RADIANT_BLE_DEC_HRS_CONTACT) != 0u;
	if ((out->flags & RADIANT_BLE_DEC_HRS_ENERGY) != 0u) {
		out->has_energy = true;
		out->energy_kj = get_u16(&c);
	}
	if ((out->flags & RADIANT_BLE_DEC_HRS_RR) != 0u && !c.short_read) {
		/* The RR-Intervals run to the end of the value: at least one
		 * whole interval, and no half of one. */
		rest = c.len - c.off;
		if (rest < 2u || (rest % 2u) != 0u) {
			c.short_read = true;
		} else {
			out->has_rr = true;
			out->rr_count = rest / 2u;
			out->rr_raw = take(&c, rest);
		}
	}
	return finish(&c, out, sizeof(*out));
}

uint16_t radiant_ble_dec_hrs_rr(const struct radiant_ble_dec_hrs *m, size_t i)
{
	if (m == NULL || !m->has_rr || m->rr_raw == NULL || i >= m->rr_count) {
		return 0u;
	}
	return (uint16_t)(m->rr_raw[2u * i] | ((uint16_t)m->rr_raw[2u * i + 1u] << 8));
}

/* ── CPS ─────────────────────────────────────────────────────────────────── */

int radiant_ble_decode_cps(const uint8_t *buf, size_t len,
			   struct radiant_ble_dec_cps *out)
{
	struct cursor c = { .buf = buf, .len = len };
	uint16_t f;
	uint32_t angles;

	if (out == NULL) {
		return -EINVAL;
	}
	memset(out, 0, sizeof(*out));
	if (buf == NULL) {
		return -EINVAL;
	}

	f = get_u16(&c);
	out->flags = f;
	out->power_w = get_s16(&c);
	out->balance_ref_left = (f & RADIANT_BLE_DEC_CPS_BALANCE_REF_LEFT) != 0u;
	out->torque_crank_based = (f & RADIANT_BLE_DEC_CPS_TORQUE_CRANK) != 0u;
	out->offset_compensation = (f & RADIANT_BLE_DEC_CPS_OFFSET_COMP) != 0u;

	/* The optional fields, in the order of their flag bits (CPS 1.1
	 * 3.2, the characteristic's field order). */
	if ((f & RADIANT_BLE_DEC_CPS_BALANCE) != 0u) {
		out->has_balance = true;
		out->balance_half_pct = get_u8(&c);
	}
	if ((f & RADIANT_BLE_DEC_CPS_ACC_TORQUE) != 0u) {
		out->has_acc_torque = true;
		out->acc_torque_32nds_nm = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_CPS_WHEEL) != 0u) {
		out->has_wheel = true;
		out->wheel_revs = get_u32(&c);
		out->wheel_event_2048ths = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_CPS_CRANK) != 0u) {
		out->has_crank = true;
		out->crank_revs = get_u16(&c);
		out->crank_event_1024ths = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_CPS_EXTREME_FORCE) != 0u) {
		out->has_extreme_force = true;
		out->force_max_n = get_s16(&c);
		out->force_min_n = get_s16(&c);
	}
	if ((f & RADIANT_BLE_DEC_CPS_EXTREME_TORQUE) != 0u) {
		out->has_extreme_torque = true;
		out->torque_max_32nds_nm = get_s16(&c);
		out->torque_min_32nds_nm = get_s16(&c);
	}
	if ((f & RADIANT_BLE_DEC_CPS_EXTREME_ANGLES) != 0u) {
		out->has_extreme_angles = true;
		angles = get_u24(&c);
		out->angle_max_deg = (uint16_t)(angles & 0x0FFFu);
		out->angle_min_deg = (uint16_t)(angles >> 12);
	}
	if ((f & RADIANT_BLE_DEC_CPS_TOP_DEAD_SPOT) != 0u) {
		out->has_top_dead_spot = true;
		out->top_dead_spot_deg = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_CPS_BOTTOM_DEAD_SPOT) != 0u) {
		out->has_bottom_dead_spot = true;
		out->bottom_dead_spot_deg = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_CPS_ACC_ENERGY) != 0u) {
		out->has_acc_energy = true;
		out->acc_energy_kj = get_u16(&c);
	}
	return finish(&c, out, sizeof(*out));
}

/* ── CSC ─────────────────────────────────────────────────────────────────── */

int radiant_ble_decode_csc(const uint8_t *buf, size_t len,
			   struct radiant_ble_dec_csc *out)
{
	struct cursor c = { .buf = buf, .len = len };

	if (out == NULL) {
		return -EINVAL;
	}
	memset(out, 0, sizeof(*out));
	if (buf == NULL) {
		return -EINVAL;
	}

	out->flags = get_u8(&c);
	if ((out->flags & RADIANT_BLE_DEC_CSC_WHEEL) != 0u) {
		out->has_wheel = true;
		out->wheel_revs = get_u32(&c);
		out->wheel_event_1024ths = get_u16(&c);
	}
	if ((out->flags & RADIANT_BLE_DEC_CSC_CRANK) != 0u) {
		out->has_crank = true;
		out->crank_revs = get_u16(&c);
		out->crank_event_1024ths = get_u16(&c);
	}
	return finish(&c, out, sizeof(*out));
}

/* ── RSC ─────────────────────────────────────────────────────────────────── */

int radiant_ble_decode_rsc(const uint8_t *buf, size_t len,
			   struct radiant_ble_dec_rsc *out)
{
	struct cursor c = { .buf = buf, .len = len };

	if (out == NULL) {
		return -EINVAL;
	}
	memset(out, 0, sizeof(*out));
	if (buf == NULL) {
		return -EINVAL;
	}

	out->flags = get_u8(&c);
	out->speed_256ths_mps = get_u16(&c);
	out->cadence_spm = get_u8(&c);
	out->running = (out->flags & RADIANT_BLE_DEC_RSC_RUNNING) != 0u;
	if ((out->flags & RADIANT_BLE_DEC_RSC_STRIDE) != 0u) {
		out->has_stride = true;
		out->stride_cm = get_u16(&c);
	}
	if ((out->flags & RADIANT_BLE_DEC_RSC_DISTANCE) != 0u) {
		out->has_distance = true;
		out->distance_dm = get_u32(&c);
	}
	return finish(&c, out, sizeof(*out));
}

/* ── FTMS ────────────────────────────────────────────────────────────────── */

static void get_energy(struct cursor *c, struct radiant_ble_dec_ftms_energy *e)
{
	e->total_kcal = get_u16(c);
	e->per_hour_kcal = get_u16(c);
	e->per_minute_kcal = get_u8(c);
}

/*
 * THE OTHER LAYOUT. Two FTMS fields have two widths on the air: Resistance
 * Level in the bike, rower and cross trainer records (sint16 per FTMS 1.0 and
 * deployed devices; uint8 x10 per GSS 2025) and Treadmill Instantaneous /
 * Average Pace (uint16 s per 500 m per GSS; uint8 0.1 km/min per FTMS 1.0).
 * Each decoder reads the chosen width first. Only when that runs short does it
 * read the narrow width, and it keeps the result only if the packet then ends
 * exactly on its last field: one byte short per narrow field is the narrow
 * layout, not a truncated packet. Any other length stays -EMSGSIZE.
 */
static int decode_ftms_bike(const uint8_t *buf, size_t len, struct radiant_ble_dec_ftms_bike *out,
			    bool narrow)
{
	struct cursor c = { .buf = buf, .len = len };
	uint16_t f;

	memset(out, 0, sizeof(*out));
	f = get_u16(&c);
	out->flags = f;
	out->more_data = (f & RADIANT_BLE_DEC_IBD_MORE_DATA) != 0u;
	/* Fields in flag-bit order (GSS 3.127, Table 3.211). */
	if (!out->more_data && !c.short_read) {
		out->has_speed = true;
		out->speed_centi_kph = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_IBD_AVG_SPEED) != 0u) {
		out->has_avg_speed = true;
		out->avg_speed_centi_kph = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_IBD_CADENCE) != 0u) {
		out->has_cadence = true;
		out->cadence_half_rpm = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_IBD_AVG_CADENCE) != 0u) {
		out->has_avg_cadence = true;
		out->avg_cadence_half_rpm = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_IBD_DISTANCE) != 0u) {
		out->has_distance = true;
		out->distance_m = get_u24(&c);
	}
	if ((f & RADIANT_BLE_DEC_IBD_RESISTANCE) != 0u) {
		out->has_resistance = true;
		/* sint16 per FTMS 1.0 and deployed devices first; GSS 2025's
		 * uint8 x10 is the narrow layout (header comment). */
		if (narrow) {
			out->resistance_narrow = true;
			out->resistance = (int16_t)(get_u8(&c) * 10);
		} else {
			out->resistance = get_s16(&c);
		}
	}
	if ((f & RADIANT_BLE_DEC_IBD_POWER) != 0u) {
		out->has_power = true;
		out->power_w = get_s16(&c);
	}
	if ((f & RADIANT_BLE_DEC_IBD_AVG_POWER) != 0u) {
		out->has_avg_power = true;
		out->avg_power_w = get_s16(&c);
	}
	if ((f & RADIANT_BLE_DEC_IBD_ENERGY) != 0u) {
		out->has_energy = true;
		get_energy(&c, &out->energy);
	}
	if ((f & RADIANT_BLE_DEC_IBD_HEART_RATE) != 0u) {
		out->has_heart_rate = true;
		out->heart_rate_bpm = get_u8(&c);
	}
	if ((f & RADIANT_BLE_DEC_IBD_MET) != 0u) {
		out->has_met = true;
		out->met_tenths = get_u8(&c);
	}
	if ((f & RADIANT_BLE_DEC_IBD_ELAPSED) != 0u) {
		out->has_elapsed = true;
		out->elapsed_s = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_IBD_REMAINING) != 0u) {
		out->has_remaining = true;
		out->remaining_s = get_u16(&c);
	}
	return finish(&c, out, sizeof(*out));
}

int radiant_ble_decode_ftms_bike(const uint8_t *buf, size_t len,
				 struct radiant_ble_dec_ftms_bike *out)
{
	int rc;

	if (out == NULL) {
		return -EINVAL;
	}
	memset(out, 0, sizeof(*out));
	if (buf == NULL) {
		return -EINVAL;
	}
	rc = decode_ftms_bike(buf, len, out, false);
	if (rc == -EMSGSIZE && len >= 2u &&
	    ((buf[0] | ((uint16_t)buf[1] << 8)) & RADIANT_BLE_DEC_IBD_RESISTANCE) != 0u) {
		rc = decode_ftms_bike(buf, len, out, true);
		if (rc >= 0 && (size_t)rc != len) {
			memset(out, 0, sizeof(*out));
			rc = -EMSGSIZE;
		}
	}
	return rc;
}

/* FTMS 1.0 pace, uint8 in 0.1 km/min, as s per 500 m: 300 / p, rounded. A
 * stopped belt (0) stays 0, which the uint16 layout cannot mean otherwise. */
static uint16_t pace_of_ftms10(uint8_t p)
{
	return (p == 0u) ? 0u : (uint16_t)((300u + p / 2u) / p);
}

static int decode_ftms_treadmill(const uint8_t *buf, size_t len,
				 struct radiant_ble_dec_ftms_treadmill *out, bool narrow)
{
	struct cursor c = { .buf = buf, .len = len };
	uint16_t f;

	memset(out, 0, sizeof(*out));
	f = get_u16(&c);
	out->flags = f;
	out->more_data = (f & RADIANT_BLE_DEC_TMD_MORE_DATA) != 0u;
	/* Fields in flag-bit order (GSS 3.241, Table 3.356). */
	if (!out->more_data && !c.short_read) {
		out->has_speed = true;
		out->speed_centi_kph = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_TMD_AVG_SPEED) != 0u) {
		out->has_avg_speed = true;
		out->avg_speed_centi_kph = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_TMD_DISTANCE) != 0u) {
		out->has_distance = true;
		out->distance_m = get_u24(&c);
	}
	if ((f & RADIANT_BLE_DEC_TMD_INCLINATION) != 0u) {
		out->has_inclination = true;
		out->inclination_tenth_pct = get_s16(&c);
		out->ramp_angle_tenth_deg = get_s16(&c);
	}
	if ((f & RADIANT_BLE_DEC_TMD_ELEVATION) != 0u) {
		out->has_elevation = true;
		out->pos_elevation_dm = get_u16(&c);
		out->neg_elevation_dm = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_TMD_PACE) != 0u) {
		out->has_pace = true;
		out->pace_s_per_500m = narrow ? pace_of_ftms10(get_u8(&c)) : get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_TMD_AVG_PACE) != 0u) {
		out->has_avg_pace = true;
		out->avg_pace_s_per_500m = narrow ? pace_of_ftms10(get_u8(&c)) : get_u16(&c);
	}
	out->pace_narrow = narrow && (out->has_pace || out->has_avg_pace);
	if ((f & RADIANT_BLE_DEC_TMD_ENERGY) != 0u) {
		out->has_energy = true;
		get_energy(&c, &out->energy);
	}
	if ((f & RADIANT_BLE_DEC_TMD_HEART_RATE) != 0u) {
		out->has_heart_rate = true;
		out->heart_rate_bpm = get_u8(&c);
	}
	if ((f & RADIANT_BLE_DEC_TMD_MET) != 0u) {
		out->has_met = true;
		out->met_tenths = get_u8(&c);
	}
	if ((f & RADIANT_BLE_DEC_TMD_ELAPSED) != 0u) {
		out->has_elapsed = true;
		out->elapsed_s = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_TMD_REMAINING) != 0u) {
		out->has_remaining = true;
		out->remaining_s = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_TMD_FORCE_POWER) != 0u) {
		out->has_force_power = true;
		out->force_on_belt_n = get_s16(&c);
		out->power_w = get_s16(&c);
	}
	return finish(&c, out, sizeof(*out));
}

int radiant_ble_decode_ftms_treadmill(const uint8_t *buf, size_t len,
				      struct radiant_ble_dec_ftms_treadmill *out)
{
	int rc;

	if (out == NULL) {
		return -EINVAL;
	}
	memset(out, 0, sizeof(*out));
	if (buf == NULL) {
		return -EINVAL;
	}
	rc = decode_ftms_treadmill(buf, len, out, false);
	if (rc == -EMSGSIZE && len >= 2u &&
	    ((buf[0] | ((uint16_t)buf[1] << 8)) &
	     (RADIANT_BLE_DEC_TMD_PACE | RADIANT_BLE_DEC_TMD_AVG_PACE)) != 0u) {
		rc = decode_ftms_treadmill(buf, len, out, true);
		if (rc >= 0 && (size_t)rc != len) {
			memset(out, 0, sizeof(*out));
			rc = -EMSGSIZE;
		}
	}
	return rc;
}

static int decode_ftms_cross_trainer(const uint8_t *buf, size_t len,
				     struct radiant_ble_dec_ftms_cross_trainer *out, bool narrow)
{
	struct cursor c = { .buf = buf, .len = len };
	uint32_t f;

	memset(out, 0, sizeof(*out));
	f = get_u24(&c); /* 3 bytes of flags in this record */
	out->flags = f;
	out->more_data = (f & RADIANT_BLE_DEC_CTD_MORE_DATA) != 0u;
	out->backward = (f & RADIANT_BLE_DEC_CTD_BACKWARD) != 0u;
	/* Fields in flag-bit order. */
	if (!out->more_data && !c.short_read) {
		out->has_speed = true;
		out->speed_centi_kph = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_CTD_AVG_SPEED) != 0u) {
		out->has_avg_speed = true;
		out->avg_speed_centi_kph = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_CTD_DISTANCE) != 0u) {
		out->has_distance = true;
		out->distance_m = get_u24(&c);
	}
	if ((f & RADIANT_BLE_DEC_CTD_STEP_RATE) != 0u) {
		out->has_step_rate = true;
		out->step_rate_spm = get_u16(&c);
		out->avg_step_rate_spm = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_CTD_STRIDES) != 0u) {
		out->has_strides = true;
		out->stride_tenths = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_CTD_ELEVATION) != 0u) {
		out->has_elevation = true;
		out->pos_elevation_m = get_u16(&c);
		out->neg_elevation_m = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_CTD_INCLINATION) != 0u) {
		out->has_inclination = true;
		out->inclination_tenth_pct = get_s16(&c);
		out->ramp_angle_tenth_deg = get_s16(&c);
	}
	if ((f & RADIANT_BLE_DEC_CTD_RESISTANCE) != 0u) {
		out->has_resistance = true;
		if (narrow) {
			out->resistance_narrow = true;
			/* x10 per the GSS, and x10 for tenths. */
			out->resistance_tenths = (int16_t)(get_u8(&c) * 100);
		} else {
			out->resistance_tenths = get_s16(&c);
		}
	}
	if ((f & RADIANT_BLE_DEC_CTD_POWER) != 0u) {
		out->has_power = true;
		out->power_w = get_s16(&c);
	}
	if ((f & RADIANT_BLE_DEC_CTD_AVG_POWER) != 0u) {
		out->has_avg_power = true;
		out->avg_power_w = get_s16(&c);
	}
	if ((f & RADIANT_BLE_DEC_CTD_ENERGY) != 0u) {
		out->has_energy = true;
		get_energy(&c, &out->energy);
	}
	if ((f & RADIANT_BLE_DEC_CTD_HEART_RATE) != 0u) {
		out->has_heart_rate = true;
		out->heart_rate_bpm = get_u8(&c);
	}
	if ((f & RADIANT_BLE_DEC_CTD_MET) != 0u) {
		out->has_met = true;
		out->met_tenths = get_u8(&c);
	}
	if ((f & RADIANT_BLE_DEC_CTD_ELAPSED) != 0u) {
		out->has_elapsed = true;
		out->elapsed_s = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_CTD_REMAINING) != 0u) {
		out->has_remaining = true;
		out->remaining_s = get_u16(&c);
	}
	return finish(&c, out, sizeof(*out));
}

int radiant_ble_decode_ftms_cross_trainer(const uint8_t *buf, size_t len,
					  struct radiant_ble_dec_ftms_cross_trainer *out)
{
	int rc;

	if (out == NULL) {
		return -EINVAL;
	}
	memset(out, 0, sizeof(*out));
	if (buf == NULL) {
		return -EINVAL;
	}
	rc = decode_ftms_cross_trainer(buf, len, out, false);
	if (rc == -EMSGSIZE && len >= 3u && (buf[0] & RADIANT_BLE_DEC_CTD_RESISTANCE) != 0u) {
		rc = decode_ftms_cross_trainer(buf, len, out, true);
		if (rc >= 0 && (size_t)rc != len) {
			memset(out, 0, sizeof(*out));
			rc = -EMSGSIZE;
		}
	}
	return rc;
}

int radiant_ble_decode_ftms_step_climber(const uint8_t *buf, size_t len,
					 struct radiant_ble_dec_ftms_step_climber *out)
{
	struct cursor c = { .buf = buf, .len = len };
	uint16_t f;

	if (out == NULL) {
		return -EINVAL;
	}
	memset(out, 0, sizeof(*out));
	if (buf == NULL) {
		return -EINVAL;
	}

	f = get_u16(&c);
	out->flags = f;
	out->more_data = (f & RADIANT_BLE_DEC_STEP_MORE_DATA) != 0u;
	/* Fields in flag-bit order. */
	if (!out->more_data && !c.short_read) {
		out->has_floors = true;
		out->floors = get_u16(&c);
		out->step_count = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_STEP_STEP_RATE) != 0u) {
		out->has_step_rate = true;
		out->step_rate_spm = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_STEP_AVG_RATE) != 0u) {
		out->has_avg_step_rate = true;
		out->avg_step_rate_spm = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_STEP_ELEVATION) != 0u) {
		out->has_elevation = true;
		out->pos_elevation_m = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_STEP_ENERGY) != 0u) {
		out->has_energy = true;
		get_energy(&c, &out->energy);
	}
	if ((f & RADIANT_BLE_DEC_STEP_HEART_RATE) != 0u) {
		out->has_heart_rate = true;
		out->heart_rate_bpm = get_u8(&c);
	}
	if ((f & RADIANT_BLE_DEC_STEP_MET) != 0u) {
		out->has_met = true;
		out->met_tenths = get_u8(&c);
	}
	if ((f & RADIANT_BLE_DEC_STEP_ELAPSED) != 0u) {
		out->has_elapsed = true;
		out->elapsed_s = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_STEP_REMAINING) != 0u) {
		out->has_remaining = true;
		out->remaining_s = get_u16(&c);
	}
	return finish(&c, out, sizeof(*out));
}

int radiant_ble_decode_ftms_stair_climber(const uint8_t *buf, size_t len,
					  struct radiant_ble_dec_ftms_stair_climber *out)
{
	struct cursor c = { .buf = buf, .len = len };
	uint16_t f;

	if (out == NULL) {
		return -EINVAL;
	}
	memset(out, 0, sizeof(*out));
	if (buf == NULL) {
		return -EINVAL;
	}

	f = get_u16(&c);
	out->flags = f;
	out->more_data = (f & RADIANT_BLE_DEC_STAIR_MORE_DATA) != 0u;
	/* Fields in flag-bit order. */
	if (!out->more_data && !c.short_read) {
		out->has_floors = true;
		out->floors = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_STAIR_STEP_RATE) != 0u) {
		out->has_step_rate = true;
		out->step_rate_spm = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_STAIR_AVG_RATE) != 0u) {
		out->has_avg_step_rate = true;
		out->avg_step_rate_spm = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_STAIR_ELEVATION) != 0u) {
		out->has_elevation = true;
		out->pos_elevation_m = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_STAIR_STRIDES) != 0u) {
		out->has_strides = true;
		out->stride_count = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_STAIR_ENERGY) != 0u) {
		out->has_energy = true;
		get_energy(&c, &out->energy);
	}
	if ((f & RADIANT_BLE_DEC_STAIR_HEART_RATE) != 0u) {
		out->has_heart_rate = true;
		out->heart_rate_bpm = get_u8(&c);
	}
	if ((f & RADIANT_BLE_DEC_STAIR_MET) != 0u) {
		out->has_met = true;
		out->met_tenths = get_u8(&c);
	}
	if ((f & RADIANT_BLE_DEC_STAIR_ELAPSED) != 0u) {
		out->has_elapsed = true;
		out->elapsed_s = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_STAIR_REMAINING) != 0u) {
		out->has_remaining = true;
		out->remaining_s = get_u16(&c);
	}
	return finish(&c, out, sizeof(*out));
}

static int decode_ftms_rower(const uint8_t *buf, size_t len, struct radiant_ble_dec_ftms_rower *out,
			     bool narrow)
{
	struct cursor c = { .buf = buf, .len = len };
	uint16_t f;

	memset(out, 0, sizeof(*out));
	f = get_u16(&c);
	out->flags = f;
	out->more_data = (f & RADIANT_BLE_DEC_RWD_MORE_DATA) != 0u;
	/* Fields in flag-bit order. */
	if (!out->more_data && !c.short_read) {
		out->has_stroke = true;
		out->stroke_rate_half_spm = get_u8(&c);
		out->stroke_count = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_RWD_AVG_RATE) != 0u) {
		out->has_avg_stroke_rate = true;
		out->avg_stroke_rate_half_spm = get_u8(&c);
	}
	if ((f & RADIANT_BLE_DEC_RWD_DISTANCE) != 0u) {
		out->has_distance = true;
		out->distance_m = get_u24(&c);
	}
	if ((f & RADIANT_BLE_DEC_RWD_PACE) != 0u) {
		out->has_pace = true;
		out->pace_s_per_500m = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_RWD_AVG_PACE) != 0u) {
		out->has_avg_pace = true;
		out->avg_pace_s_per_500m = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_RWD_POWER) != 0u) {
		out->has_power = true;
		out->power_w = get_s16(&c);
	}
	if ((f & RADIANT_BLE_DEC_RWD_AVG_POWER) != 0u) {
		out->has_avg_power = true;
		out->avg_power_w = get_s16(&c);
	}
	if ((f & RADIANT_BLE_DEC_RWD_RESISTANCE) != 0u) {
		out->has_resistance = true;
		if (narrow) {
			out->resistance_narrow = true;
			out->resistance = (int16_t)(get_u8(&c) * 10);
		} else {
			out->resistance = get_s16(&c);
		}
	}
	if ((f & RADIANT_BLE_DEC_RWD_ENERGY) != 0u) {
		out->has_energy = true;
		get_energy(&c, &out->energy);
	}
	if ((f & RADIANT_BLE_DEC_RWD_HEART_RATE) != 0u) {
		out->has_heart_rate = true;
		out->heart_rate_bpm = get_u8(&c);
	}
	if ((f & RADIANT_BLE_DEC_RWD_MET) != 0u) {
		out->has_met = true;
		out->met_tenths = get_u8(&c);
	}
	if ((f & RADIANT_BLE_DEC_RWD_ELAPSED) != 0u) {
		out->has_elapsed = true;
		out->elapsed_s = get_u16(&c);
	}
	if ((f & RADIANT_BLE_DEC_RWD_REMAINING) != 0u) {
		out->has_remaining = true;
		out->remaining_s = get_u16(&c);
	}
	return finish(&c, out, sizeof(*out));
}

int radiant_ble_decode_ftms_rower(const uint8_t *buf, size_t len,
				  struct radiant_ble_dec_ftms_rower *out)
{
	int rc;

	if (out == NULL) {
		return -EINVAL;
	}
	memset(out, 0, sizeof(*out));
	if (buf == NULL) {
		return -EINVAL;
	}
	rc = decode_ftms_rower(buf, len, out, false);
	if (rc == -EMSGSIZE && len >= 2u && (buf[0] & RADIANT_BLE_DEC_RWD_RESISTANCE) != 0u) {
		rc = decode_ftms_rower(buf, len, out, true);
		if (rc >= 0 && (size_t)rc != len) {
			memset(out, 0, sizeof(*out));
			rc = -EMSGSIZE;
		}
	}
	return rc;
}
