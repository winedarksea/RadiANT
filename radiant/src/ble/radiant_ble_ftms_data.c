/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_ftms_data.c - the encoders for the six FTMS data records. Pure:
 * no kernel, no Bluetooth host. See <radiant/radiant_ble_ftms_data.h>.
 */

#include <errno.h>

#include <radiant/radiant_ble_ftms_data.h>

struct wr {
	uint8_t *buf;
	size_t n;
};

static void u8(struct wr *w, uint8_t v)
{
	w->buf[w->n++] = v;
}

static void le16(struct wr *w, uint16_t v)
{
	w->buf[w->n++] = (uint8_t)(v & 0xFFu);
	w->buf[w->n++] = (uint8_t)(v >> 8);
}

static void le24(struct wr *w, uint32_t v)
{
	w->buf[w->n++] = (uint8_t)(v & 0xFFu);
	w->buf[w->n++] = (uint8_t)((v >> 8) & 0xFFu);
	w->buf[w->n++] = (uint8_t)((v >> 16) & 0xFFu);
}

/* ── Treadmill Data ─────────────────────────────────────────────────────── */

int radiant_ble_ftms_treadmill_data_len(uint16_t flags)
{
	int n = 2;

	if ((flags & RADIANT_BLE_FTMS_TD_RESERVED) != 0u) {
		return -EINVAL;
	}
	n += ((flags & RADIANT_BLE_FTMS_TD_MORE_DATA) == 0u) ? 2 : 0;
	n += ((flags & RADIANT_BLE_FTMS_TD_AVERAGE_SPEED) != 0u) ? 2 : 0;
	n += ((flags & RADIANT_BLE_FTMS_TD_TOTAL_DISTANCE) != 0u) ? 3 : 0;
	n += ((flags & RADIANT_BLE_FTMS_TD_INCLINATION) != 0u) ? 4 : 0;
	n += ((flags & RADIANT_BLE_FTMS_TD_ELEVATION_GAIN) != 0u) ? 4 : 0;
	n += ((flags & RADIANT_BLE_FTMS_TD_INST_PACE) != 0u) ? 2 : 0;
	n += ((flags & RADIANT_BLE_FTMS_TD_AVERAGE_PACE) != 0u) ? 2 : 0;
	n += ((flags & RADIANT_BLE_FTMS_TD_EXPENDED_ENERGY) != 0u) ? 5 : 0;
	n += ((flags & RADIANT_BLE_FTMS_TD_HEART_RATE) != 0u) ? 1 : 0;
	n += ((flags & RADIANT_BLE_FTMS_TD_METABOLIC_EQUIV) != 0u) ? 1 : 0;
	n += ((flags & RADIANT_BLE_FTMS_TD_ELAPSED_TIME) != 0u) ? 2 : 0;
	n += ((flags & RADIANT_BLE_FTMS_TD_REMAINING_TIME) != 0u) ? 2 : 0;
	n += ((flags & RADIANT_BLE_FTMS_TD_FORCE_POWER) != 0u) ? 4 : 0;
	return n;
}

int radiant_ble_ftms_treadmill_data_encode(const struct radiant_ble_ftms_treadmill_data *d,
					   uint8_t *buf, size_t cap)
{
	struct wr w = { .buf = buf, .n = 0u };
	uint16_t f;
	int need;

	if (d == NULL || buf == NULL) {
		return -EINVAL;
	}
	f = d->flags;
	need = radiant_ble_ftms_treadmill_data_len(f);
	if (need < 0) {
		return need;
	}
	if (cap < (size_t)need) {
		return -ENOMEM;
	}

	le16(&w, f);
	if ((f & RADIANT_BLE_FTMS_TD_MORE_DATA) == 0u) {
		le16(&w, d->speed);
	}
	if ((f & RADIANT_BLE_FTMS_TD_AVERAGE_SPEED) != 0u) {
		le16(&w, d->avg_speed);
	}
	if ((f & RADIANT_BLE_FTMS_TD_TOTAL_DISTANCE) != 0u) {
		le24(&w, d->total_distance_m);
	}
	if ((f & RADIANT_BLE_FTMS_TD_INCLINATION) != 0u) {
		le16(&w, (uint16_t)d->inclination);
		le16(&w, (uint16_t)d->ramp_angle);
	}
	if ((f & RADIANT_BLE_FTMS_TD_ELEVATION_GAIN) != 0u) {
		le16(&w, d->pos_elevation);
		le16(&w, d->neg_elevation);
	}
	if ((f & RADIANT_BLE_FTMS_TD_INST_PACE) != 0u) {
		le16(&w, d->inst_pace_s);
	}
	if ((f & RADIANT_BLE_FTMS_TD_AVERAGE_PACE) != 0u) {
		le16(&w, d->avg_pace_s);
	}
	if ((f & RADIANT_BLE_FTMS_TD_EXPENDED_ENERGY) != 0u) {
		le16(&w, d->total_energy_kcal);
		le16(&w, d->energy_per_hour_kcal);
		u8(&w, d->energy_per_minute_kcal);
	}
	if ((f & RADIANT_BLE_FTMS_TD_HEART_RATE) != 0u) {
		u8(&w, d->heart_rate_bpm);
	}
	if ((f & RADIANT_BLE_FTMS_TD_METABOLIC_EQUIV) != 0u) {
		u8(&w, d->met);
	}
	if ((f & RADIANT_BLE_FTMS_TD_ELAPSED_TIME) != 0u) {
		le16(&w, d->elapsed_s);
	}
	if ((f & RADIANT_BLE_FTMS_TD_REMAINING_TIME) != 0u) {
		le16(&w, d->remaining_s);
	}
	if ((f & RADIANT_BLE_FTMS_TD_FORCE_POWER) != 0u) {
		le16(&w, (uint16_t)d->force_on_belt_n);
		le16(&w, (uint16_t)d->power_w);
	}
	return (int)w.n;
}

/* ── Indoor Bike Data ───────────────────────────────────────────────────── */

int radiant_ble_ftms_indoor_bike_data_len(uint16_t flags)
{
	int n = 2;

	if ((flags & RADIANT_BLE_FTMS_IBD_RESERVED) != 0u) {
		return -EINVAL;
	}
	n += ((flags & RADIANT_BLE_FTMS_IBD_MORE_DATA) == 0u) ? 2 : 0;
	n += ((flags & RADIANT_BLE_FTMS_IBD_AVERAGE_SPEED) != 0u) ? 2 : 0;
	n += ((flags & RADIANT_BLE_FTMS_IBD_INST_CADENCE) != 0u) ? 2 : 0;
	n += ((flags & RADIANT_BLE_FTMS_IBD_AVERAGE_CADENCE) != 0u) ? 2 : 0;
	n += ((flags & RADIANT_BLE_FTMS_IBD_TOTAL_DISTANCE) != 0u) ? 3 : 0;
	n += ((flags & RADIANT_BLE_FTMS_IBD_RESISTANCE) != 0u) ? 2 : 0;
	n += ((flags & RADIANT_BLE_FTMS_IBD_INST_POWER) != 0u) ? 2 : 0;
	n += ((flags & RADIANT_BLE_FTMS_IBD_AVERAGE_POWER) != 0u) ? 2 : 0;
	n += ((flags & RADIANT_BLE_FTMS_IBD_EXPENDED_ENERGY) != 0u) ? 5 : 0;
	n += ((flags & RADIANT_BLE_FTMS_IBD_HEART_RATE) != 0u) ? 1 : 0;
	n += ((flags & RADIANT_BLE_FTMS_IBD_METABOLIC_EQUIV) != 0u) ? 1 : 0;
	n += ((flags & RADIANT_BLE_FTMS_IBD_ELAPSED_TIME) != 0u) ? 2 : 0;
	n += ((flags & RADIANT_BLE_FTMS_IBD_REMAINING_TIME) != 0u) ? 2 : 0;
	return n;
}

int radiant_ble_ftms_indoor_bike_data_encode(const struct radiant_ble_ftms_indoor_bike_data *d,
					     uint8_t *buf, size_t cap)
{
	struct wr w = { .buf = buf, .n = 0u };
	uint16_t f;
	int need;

	if (d == NULL || buf == NULL) {
		return -EINVAL;
	}
	f = d->flags;
	need = radiant_ble_ftms_indoor_bike_data_len(f);
	if (need < 0) {
		return need;
	}
	if (cap < (size_t)need) {
		return -ENOMEM;
	}

	le16(&w, f);
	if ((f & RADIANT_BLE_FTMS_IBD_MORE_DATA) == 0u) {
		le16(&w, d->speed);
	}
	if ((f & RADIANT_BLE_FTMS_IBD_AVERAGE_SPEED) != 0u) {
		le16(&w, d->avg_speed);
	}
	if ((f & RADIANT_BLE_FTMS_IBD_INST_CADENCE) != 0u) {
		le16(&w, d->cadence);
	}
	if ((f & RADIANT_BLE_FTMS_IBD_AVERAGE_CADENCE) != 0u) {
		le16(&w, d->avg_cadence);
	}
	if ((f & RADIANT_BLE_FTMS_IBD_TOTAL_DISTANCE) != 0u) {
		le24(&w, d->total_distance_m);
	}
	if ((f & RADIANT_BLE_FTMS_IBD_RESISTANCE) != 0u) {
		le16(&w, (uint16_t)d->resistance);
	}
	if ((f & RADIANT_BLE_FTMS_IBD_INST_POWER) != 0u) {
		le16(&w, (uint16_t)d->power_w);
	}
	if ((f & RADIANT_BLE_FTMS_IBD_AVERAGE_POWER) != 0u) {
		le16(&w, (uint16_t)d->avg_power_w);
	}
	if ((f & RADIANT_BLE_FTMS_IBD_EXPENDED_ENERGY) != 0u) {
		le16(&w, d->total_energy_kcal);
		le16(&w, d->energy_per_hour_kcal);
		u8(&w, d->energy_per_minute_kcal);
	}
	if ((f & RADIANT_BLE_FTMS_IBD_HEART_RATE) != 0u) {
		u8(&w, d->heart_rate_bpm);
	}
	if ((f & RADIANT_BLE_FTMS_IBD_METABOLIC_EQUIV) != 0u) {
		u8(&w, d->met);
	}
	if ((f & RADIANT_BLE_FTMS_IBD_ELAPSED_TIME) != 0u) {
		le16(&w, d->elapsed_s);
	}
	if ((f & RADIANT_BLE_FTMS_IBD_REMAINING_TIME) != 0u) {
		le16(&w, d->remaining_s);
	}
	return (int)w.n;
}

/* ── The other four: lengths and splitting ──────────────────────────────── */

/*
 * Each record below has a table of the bytes its flag bits announce, in record
 * order, which is bit order. Entry 0 is what a CLEAR More Data bit announces.
 */

/* The record's length after its Flags field. */
static int fields_len(uint32_t flags, const uint8_t *size, unsigned int bits)
{
	int n = ((flags & 1u) == 0u) ? size[0] : 0;

	for (unsigned int bit = 1u; bit < bits; bit++) {
		n += ((flags & (1u << bit)) != 0u) ? size[bit] : 0;
	}
	return n;
}

/*
 * The flags of part `part` of a record split per FTMS 4.19: 1 and *out, or 0
 * when there is no such part. `head` is the size of the Flags field; the
 * caller has checked cap against RADIANT_BLE_FTMS_PART_MIN_CAP.
 */
static int part_flags(uint32_t flags, const uint8_t *size, unsigned int bits, size_t head,
		      unsigned int part, size_t cap, uint32_t *out)
{
	uint32_t last = 0u;
	size_t room = cap - head - size[0];
	unsigned int n = 0u;
	unsigned int top;
	unsigned int bit = 1u;

	/* The LAST part first: the gated fields, then whole fields from the
	 * end of the record while they fit. */
	for (top = bits - 1u; top >= 1u; top--) {
		if ((flags & (1u << top)) == 0u) {
			continue;
		}
		if (size[top] > room) {
			break;
		}
		room -= size[top];
		last |= 1u << top;
	}

	/* What is left (bits 1..top) goes in the parts before it, in record
	 * order. */
	while (bit <= top) {
		uint32_t fields = 0u;

		room = cap - head;
		for (; bit <= top; bit++) {
			if ((flags & (1u << bit)) == 0u) {
				continue;
			}
			if (size[bit] > room) {
				break;
			}
			room -= size[bit];
			fields |= 1u << bit;
		}
		if (n == part) {
			*out = fields | 1u; /* More Data: not the last */
			return 1;
		}
		n++;
	}
	*out = last;
	return (n == part) ? 1 : 0;
}

/* ── Cross Trainer Data ──────────────────────────────────────────────────── */

static const uint8_t cross_trainer_size[] = {
	2u, /* 0  Instantaneous Speed (when More Data is clear) */
	2u, /* 1  Average Speed */
	3u, /* 2  Total Distance */
	4u, /* 3  Steps Per Minute + Average Step Rate */
	2u, /* 4  Stride Count */
	4u, /* 5  Positive + Negative Elevation Gain */
	4u, /* 6  Inclination + Ramp Angle */
	2u, /* 7  Resistance Level */
	2u, /* 8  Instantaneous Power */
	2u, /* 9  Average Power */
	5u, /* 10 Total Energy + Per Hour + Per Minute */
	1u, /* 11 Heart Rate */
	1u, /* 12 Metabolic Equivalent */
	2u, /* 13 Elapsed Time */
	2u, /* 14 Remaining Time */
};

int radiant_ble_ftms_cross_trainer_data_len(uint32_t flags)
{
	if ((flags & RADIANT_BLE_FTMS_CTD_RESERVED) != 0u) {
		return -EINVAL;
	}
	return 3 + fields_len(flags, cross_trainer_size, sizeof(cross_trainer_size));
}

int radiant_ble_ftms_cross_trainer_data_encode(const struct radiant_ble_ftms_cross_trainer_data *d,
					       uint8_t *buf, size_t cap)
{
	struct wr w = { .buf = buf, .n = 0u };
	uint32_t f;
	int need;

	if (d == NULL || buf == NULL) {
		return -EINVAL;
	}
	f = d->flags;
	need = radiant_ble_ftms_cross_trainer_data_len(f);
	if (need < 0) {
		return need;
	}
	if (cap < (size_t)need) {
		return -ENOMEM;
	}

	le24(&w, f); /* 3 bytes of flags */
	if ((f & RADIANT_BLE_FTMS_CTD_MORE_DATA) == 0u) {
		le16(&w, d->speed);
	}
	if ((f & RADIANT_BLE_FTMS_CTD_AVERAGE_SPEED) != 0u) {
		le16(&w, d->avg_speed);
	}
	if ((f & RADIANT_BLE_FTMS_CTD_TOTAL_DISTANCE) != 0u) {
		le24(&w, d->total_distance_m);
	}
	if ((f & RADIANT_BLE_FTMS_CTD_STEP_COUNT) != 0u) {
		le16(&w, d->step_rate_spm);
		le16(&w, d->avg_step_rate_spm);
	}
	if ((f & RADIANT_BLE_FTMS_CTD_STRIDE_COUNT) != 0u) {
		le16(&w, d->stride_count);
	}
	if ((f & RADIANT_BLE_FTMS_CTD_ELEVATION_GAIN) != 0u) {
		le16(&w, d->pos_elevation_m);
		le16(&w, d->neg_elevation_m);
	}
	if ((f & RADIANT_BLE_FTMS_CTD_INCLINATION) != 0u) {
		le16(&w, (uint16_t)d->inclination);
		le16(&w, (uint16_t)d->ramp_angle);
	}
	if ((f & RADIANT_BLE_FTMS_CTD_RESISTANCE) != 0u) {
		le16(&w, (uint16_t)d->resistance);
	}
	if ((f & RADIANT_BLE_FTMS_CTD_INST_POWER) != 0u) {
		le16(&w, (uint16_t)d->power_w);
	}
	if ((f & RADIANT_BLE_FTMS_CTD_AVERAGE_POWER) != 0u) {
		le16(&w, (uint16_t)d->avg_power_w);
	}
	if ((f & RADIANT_BLE_FTMS_CTD_EXPENDED_ENERGY) != 0u) {
		le16(&w, d->total_energy_kcal);
		le16(&w, d->energy_per_hour_kcal);
		u8(&w, d->energy_per_minute_kcal);
	}
	if ((f & RADIANT_BLE_FTMS_CTD_HEART_RATE) != 0u) {
		u8(&w, d->heart_rate_bpm);
	}
	if ((f & RADIANT_BLE_FTMS_CTD_METABOLIC_EQUIV) != 0u) {
		u8(&w, d->met);
	}
	if ((f & RADIANT_BLE_FTMS_CTD_ELAPSED_TIME) != 0u) {
		le16(&w, d->elapsed_s);
	}
	if ((f & RADIANT_BLE_FTMS_CTD_REMAINING_TIME) != 0u) {
		le16(&w, d->remaining_s);
	}
	return (int)w.n;
}

int radiant_ble_ftms_cross_trainer_data_part(const struct radiant_ble_ftms_cross_trainer_data *d,
					     unsigned int part, uint8_t *buf, size_t cap)
{
	struct radiant_ble_ftms_cross_trainer_data p;
	uint32_t f;

	if (d == NULL || buf == NULL || (d->flags & RADIANT_BLE_FTMS_CTD_RESERVED) != 0u) {
		return -EINVAL;
	}
	if (cap < RADIANT_BLE_FTMS_PART_MIN_CAP) {
		return -ENOMEM;
	}
	if (part_flags(d->flags, cross_trainer_size, sizeof(cross_trainer_size), 3u, part, cap,
		       &f) == 0) {
		return 0;
	}
	p = *d;
	/* The direction is not a field: every part says it. */
	p.flags = f | (d->flags & RADIANT_BLE_FTMS_CTD_BACKWARD);
	return radiant_ble_ftms_cross_trainer_data_encode(&p, buf, cap);
}

/* ── Step Climber Data ───────────────────────────────────────────────────── */

static const uint8_t step_climber_size[] = {
	4u, /* 0  Floors + Step Count (when More Data is clear) */
	2u, /* 1  Steps Per Minute */
	2u, /* 2  Average Step Rate */
	2u, /* 3  Positive Elevation Gain */
	5u, /* 4  Total Energy + Per Hour + Per Minute */
	1u, /* 5  Heart Rate */
	1u, /* 6  Metabolic Equivalent */
	2u, /* 7  Elapsed Time */
	2u, /* 8  Remaining Time */
};

int radiant_ble_ftms_step_climber_data_len(uint16_t flags)
{
	if ((flags & RADIANT_BLE_FTMS_STEP_RESERVED) != 0u) {
		return -EINVAL;
	}
	return 2 + fields_len(flags, step_climber_size, sizeof(step_climber_size));
}

int radiant_ble_ftms_step_climber_data_encode(const struct radiant_ble_ftms_step_climber_data *d,
					      uint8_t *buf, size_t cap)
{
	struct wr w = { .buf = buf, .n = 0u };
	uint16_t f;
	int need;

	if (d == NULL || buf == NULL) {
		return -EINVAL;
	}
	f = d->flags;
	need = radiant_ble_ftms_step_climber_data_len(f);
	if (need < 0) {
		return need;
	}
	if (cap < (size_t)need) {
		return -ENOMEM;
	}

	le16(&w, f);
	if ((f & RADIANT_BLE_FTMS_STEP_MORE_DATA) == 0u) {
		le16(&w, d->floors);
		le16(&w, d->step_count);
	}
	if ((f & RADIANT_BLE_FTMS_STEP_STEP_RATE) != 0u) {
		le16(&w, d->step_rate_spm);
	}
	if ((f & RADIANT_BLE_FTMS_STEP_AVERAGE_RATE) != 0u) {
		le16(&w, d->avg_step_rate_spm);
	}
	if ((f & RADIANT_BLE_FTMS_STEP_ELEVATION_GAIN) != 0u) {
		le16(&w, d->pos_elevation_m);
	}
	if ((f & RADIANT_BLE_FTMS_STEP_EXPENDED_ENERGY) != 0u) {
		le16(&w, d->total_energy_kcal);
		le16(&w, d->energy_per_hour_kcal);
		u8(&w, d->energy_per_minute_kcal);
	}
	if ((f & RADIANT_BLE_FTMS_STEP_HEART_RATE) != 0u) {
		u8(&w, d->heart_rate_bpm);
	}
	if ((f & RADIANT_BLE_FTMS_STEP_METABOLIC_EQUIV) != 0u) {
		u8(&w, d->met);
	}
	if ((f & RADIANT_BLE_FTMS_STEP_ELAPSED_TIME) != 0u) {
		le16(&w, d->elapsed_s);
	}
	if ((f & RADIANT_BLE_FTMS_STEP_REMAINING_TIME) != 0u) {
		le16(&w, d->remaining_s);
	}
	return (int)w.n;
}

int radiant_ble_ftms_step_climber_data_part(const struct radiant_ble_ftms_step_climber_data *d,
					    unsigned int part, uint8_t *buf, size_t cap)
{
	struct radiant_ble_ftms_step_climber_data p;
	uint32_t f;

	if (d == NULL || buf == NULL || (d->flags & RADIANT_BLE_FTMS_STEP_RESERVED) != 0u) {
		return -EINVAL;
	}
	if (cap < RADIANT_BLE_FTMS_PART_MIN_CAP) {
		return -ENOMEM;
	}
	if (part_flags(d->flags, step_climber_size, sizeof(step_climber_size), 2u, part, cap,
		       &f) == 0) {
		return 0;
	}
	p = *d;
	p.flags = (uint16_t)f;
	return radiant_ble_ftms_step_climber_data_encode(&p, buf, cap);
}

/* ── Stair Climber Data ──────────────────────────────────────────────────── */

static const uint8_t stair_climber_size[] = {
	2u, /* 0  Floors (when More Data is clear) */
	2u, /* 1  Steps Per Minute */
	2u, /* 2  Average Step Rate */
	2u, /* 3  Positive Elevation Gain */
	2u, /* 4  Stride Count */
	5u, /* 5  Total Energy + Per Hour + Per Minute */
	1u, /* 6  Heart Rate */
	1u, /* 7  Metabolic Equivalent */
	2u, /* 8  Elapsed Time */
	2u, /* 9  Remaining Time */
};

int radiant_ble_ftms_stair_climber_data_len(uint16_t flags)
{
	if ((flags & RADIANT_BLE_FTMS_STAIR_RESERVED) != 0u) {
		return -EINVAL;
	}
	return 2 + fields_len(flags, stair_climber_size, sizeof(stair_climber_size));
}

int radiant_ble_ftms_stair_climber_data_encode(const struct radiant_ble_ftms_stair_climber_data *d,
					       uint8_t *buf, size_t cap)
{
	struct wr w = { .buf = buf, .n = 0u };
	uint16_t f;
	int need;

	if (d == NULL || buf == NULL) {
		return -EINVAL;
	}
	f = d->flags;
	need = radiant_ble_ftms_stair_climber_data_len(f);
	if (need < 0) {
		return need;
	}
	if (cap < (size_t)need) {
		return -ENOMEM;
	}

	le16(&w, f);
	if ((f & RADIANT_BLE_FTMS_STAIR_MORE_DATA) == 0u) {
		le16(&w, d->floors);
	}
	if ((f & RADIANT_BLE_FTMS_STAIR_STEP_RATE) != 0u) {
		le16(&w, d->step_rate_spm);
	}
	if ((f & RADIANT_BLE_FTMS_STAIR_AVERAGE_RATE) != 0u) {
		le16(&w, d->avg_step_rate_spm);
	}
	if ((f & RADIANT_BLE_FTMS_STAIR_ELEVATION_GAIN) != 0u) {
		le16(&w, d->pos_elevation_m);
	}
	if ((f & RADIANT_BLE_FTMS_STAIR_STRIDE_COUNT) != 0u) {
		le16(&w, d->stride_count);
	}
	if ((f & RADIANT_BLE_FTMS_STAIR_EXPENDED_ENERGY) != 0u) {
		le16(&w, d->total_energy_kcal);
		le16(&w, d->energy_per_hour_kcal);
		u8(&w, d->energy_per_minute_kcal);
	}
	if ((f & RADIANT_BLE_FTMS_STAIR_HEART_RATE) != 0u) {
		u8(&w, d->heart_rate_bpm);
	}
	if ((f & RADIANT_BLE_FTMS_STAIR_METABOLIC_EQUIV) != 0u) {
		u8(&w, d->met);
	}
	if ((f & RADIANT_BLE_FTMS_STAIR_ELAPSED_TIME) != 0u) {
		le16(&w, d->elapsed_s);
	}
	if ((f & RADIANT_BLE_FTMS_STAIR_REMAINING_TIME) != 0u) {
		le16(&w, d->remaining_s);
	}
	return (int)w.n;
}

int radiant_ble_ftms_stair_climber_data_part(const struct radiant_ble_ftms_stair_climber_data *d,
					     unsigned int part, uint8_t *buf, size_t cap)
{
	struct radiant_ble_ftms_stair_climber_data p;
	uint32_t f;

	if (d == NULL || buf == NULL || (d->flags & RADIANT_BLE_FTMS_STAIR_RESERVED) != 0u) {
		return -EINVAL;
	}
	if (cap < RADIANT_BLE_FTMS_PART_MIN_CAP) {
		return -ENOMEM;
	}
	if (part_flags(d->flags, stair_climber_size, sizeof(stair_climber_size), 2u, part, cap,
		       &f) == 0) {
		return 0;
	}
	p = *d;
	p.flags = (uint16_t)f;
	return radiant_ble_ftms_stair_climber_data_encode(&p, buf, cap);
}

/* ── Rower Data ──────────────────────────────────────────────────────────── */

static const uint8_t rower_size[] = {
	3u, /* 0  Stroke Rate + Stroke Count (when More Data is clear) */
	1u, /* 1  Average Stroke Rate */
	3u, /* 2  Total Distance */
	2u, /* 3  Instantaneous Pace */
	2u, /* 4  Average Pace */
	2u, /* 5  Instantaneous Power */
	2u, /* 6  Average Power */
	2u, /* 7  Resistance Level */
	5u, /* 8  Total Energy + Per Hour + Per Minute */
	1u, /* 9  Heart Rate */
	1u, /* 10 Metabolic Equivalent */
	2u, /* 11 Elapsed Time */
	2u, /* 12 Remaining Time */
};

int radiant_ble_ftms_rower_data_len(uint16_t flags)
{
	if ((flags & RADIANT_BLE_FTMS_RWD_RESERVED) != 0u) {
		return -EINVAL;
	}
	return 2 + fields_len(flags, rower_size, sizeof(rower_size));
}

int radiant_ble_ftms_rower_data_encode(const struct radiant_ble_ftms_rower_data *d, uint8_t *buf,
				       size_t cap)
{
	struct wr w = { .buf = buf, .n = 0u };
	uint16_t f;
	int need;

	if (d == NULL || buf == NULL) {
		return -EINVAL;
	}
	f = d->flags;
	need = radiant_ble_ftms_rower_data_len(f);
	if (need < 0) {
		return need;
	}
	if (cap < (size_t)need) {
		return -ENOMEM;
	}

	le16(&w, f);
	if ((f & RADIANT_BLE_FTMS_RWD_MORE_DATA) == 0u) {
		u8(&w, d->stroke_rate);
		le16(&w, d->stroke_count);
	}
	if ((f & RADIANT_BLE_FTMS_RWD_AVERAGE_RATE) != 0u) {
		u8(&w, d->avg_stroke_rate);
	}
	if ((f & RADIANT_BLE_FTMS_RWD_TOTAL_DISTANCE) != 0u) {
		le24(&w, d->total_distance_m);
	}
	if ((f & RADIANT_BLE_FTMS_RWD_INST_PACE) != 0u) {
		le16(&w, d->inst_pace_s);
	}
	if ((f & RADIANT_BLE_FTMS_RWD_AVERAGE_PACE) != 0u) {
		le16(&w, d->avg_pace_s);
	}
	if ((f & RADIANT_BLE_FTMS_RWD_INST_POWER) != 0u) {
		le16(&w, (uint16_t)d->power_w);
	}
	if ((f & RADIANT_BLE_FTMS_RWD_AVERAGE_POWER) != 0u) {
		le16(&w, (uint16_t)d->avg_power_w);
	}
	if ((f & RADIANT_BLE_FTMS_RWD_RESISTANCE) != 0u) {
		le16(&w, (uint16_t)d->resistance);
	}
	if ((f & RADIANT_BLE_FTMS_RWD_EXPENDED_ENERGY) != 0u) {
		le16(&w, d->total_energy_kcal);
		le16(&w, d->energy_per_hour_kcal);
		u8(&w, d->energy_per_minute_kcal);
	}
	if ((f & RADIANT_BLE_FTMS_RWD_HEART_RATE) != 0u) {
		u8(&w, d->heart_rate_bpm);
	}
	if ((f & RADIANT_BLE_FTMS_RWD_METABOLIC_EQUIV) != 0u) {
		u8(&w, d->met);
	}
	if ((f & RADIANT_BLE_FTMS_RWD_ELAPSED_TIME) != 0u) {
		le16(&w, d->elapsed_s);
	}
	if ((f & RADIANT_BLE_FTMS_RWD_REMAINING_TIME) != 0u) {
		le16(&w, d->remaining_s);
	}
	return (int)w.n;
}

int radiant_ble_ftms_rower_data_part(const struct radiant_ble_ftms_rower_data *d, unsigned int part,
				     uint8_t *buf, size_t cap)
{
	struct radiant_ble_ftms_rower_data p;
	uint32_t f;

	if (d == NULL || buf == NULL || (d->flags & RADIANT_BLE_FTMS_RWD_RESERVED) != 0u) {
		return -EINVAL;
	}
	if (cap < RADIANT_BLE_FTMS_PART_MIN_CAP) {
		return -ENOMEM;
	}
	if (part_flags(d->flags, rower_size, sizeof(rower_size), 2u, part, cap,
		       &f) == 0) {
		return 0;
	}
	p = *d;
	p.flags = (uint16_t)f;
	return radiant_ble_ftms_rower_data_encode(&p, buf, cap);
}
