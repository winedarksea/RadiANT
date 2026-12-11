/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * treadmill_ftms_data.c - see treadmill_ftms_data.h. Kernel-free.
 *
 * The byte layout is the module's (radiant_ble_ftms_data.c); this file is
 * the treadmill's half: which fields it has, the conversions from its own
 * state, and the Reset baseline.
 */

#include <errno.h>

#include <radiant/radiant_ble_ftms_data.h>

#include "treadmill_ftms_data.h"

void treadmill_ftms_baseline_capture(struct treadmill_ftms_baseline *b,
				     const struct treadmill_state *s)
{
	b->distance_mm = s->distance_mm;
	b->energy_mkcal = s->energy_mkcal;
	b->elapsed_ms = s->elapsed_ms;
	b->pos_vertical_mm = s->pos_vertical_mm;
	b->neg_vertical_mm = s->neg_vertical_mm;
}

/* value - base, re-basing to 0 when the accumulator went below its base. */
static uint64_t since64(uint64_t value, uint64_t *base)
{
	if (value < *base) {
		*base = 0u;
	}
	return value - *base;
}

static uint32_t since32(uint32_t value, uint32_t *base)
{
	if (value < *base) {
		*base = 0u;
	}
	return value - *base;
}

static uint16_t sat16(uint64_t v)
{
	/* 0xFFFF is the energy fields' "data not available". */
	return (v > 0xFFFEu) ? 0xFFFEu : (uint16_t)v;
}

void treadmill_ftms_data_fill(const struct treadmill_state *s, struct treadmill_ftms_baseline *b,
			      bool heart_rate, bool energy,
			      struct radiant_ble_ftms_treadmill_data *d)
{
	/* Bit 0 (More Data) CLEAR: Instantaneous Speed present. This machine
	 * has no ramp-angle sensor: "data not available". */
	*d = (struct radiant_ble_ftms_treadmill_data){
		.flags = RADIANT_BLE_FTMS_TD_TOTAL_DISTANCE | RADIANT_BLE_FTMS_TD_INCLINATION |
			 RADIANT_BLE_FTMS_TD_ELEVATION_GAIN | RADIANT_BLE_FTMS_TD_ELAPSED_TIME,
		.ramp_angle = RADIANT_BLE_FTMS_SINT16_UNKNOWN,
	};

	if (heart_rate) {
		d->flags |= RADIANT_BLE_FTMS_TD_HEART_RATE;
		d->heart_rate_bpm = s->heart_rate_bpm;
	}
	if (energy) {
		/* The same estimate as FE-C page 18: the total since Reset in
		 * whole kcal, and the tick's rate (0.1 kcal/h) per hour and per
		 * minute. */
		d->flags |= RADIANT_BLE_FTMS_TD_EXPENDED_ENERGY;
		d->total_energy_kcal = sat16(since64(s->energy_mkcal, &b->energy_mkcal) / 1000u);
		d->energy_per_hour_kcal = sat16(s->burn_rate_deci / 10u);
		d->energy_per_minute_kcal = (s->burn_rate_deci / 600u > 0xFEu)
						    ? 0xFEu
						    : (uint8_t)(s->burn_rate_deci / 600u);
	}
	d->speed = treadmill_ftms_speed_from_mm_s(s->belt_speed_mm_s);
	/* uint24 metres: the encoder sends the low 24 bits. */
	d->total_distance_m = (uint32_t)(since64(s->distance_mm, &b->distance_mm) / 1000u);
	d->inclination = treadmill_ftms_incline_from_fec(s->incline_centi_pct);
	d->pos_elevation = (uint16_t)((since32(s->pos_vertical_mm, &b->pos_vertical_mm) / 100u) &
				      0xFFFFu);
	d->neg_elevation = (uint16_t)((since32(s->neg_vertical_mm, &b->neg_vertical_mm) / 100u) &
				      0xFFFFu);
	d->elapsed_s = (uint16_t)((since32(s->elapsed_ms, &b->elapsed_ms) / 1000u) & 0xFFFFu);
}

/* Field-group sizes by flag bit, in record order (bit 0 is the speed). */
static const uint8_t field_len[13] = {
	2u, /* 0  Instantaneous Speed (when More Data is clear) */
	2u, /* 1  Average Speed */
	3u, /* 2  Total Distance */
	4u, /* 3  Inclination + Ramp Angle */
	4u, /* 4  Positive + Negative Elevation Gain */
	2u, /* 5  Instantaneous Pace */
	2u, /* 6  Average Pace */
	5u, /* 7  Total Energy + Per Hour + Per Minute */
	1u, /* 8  Heart Rate */
	1u, /* 9  Metabolic Equivalent */
	2u, /* 10 Elapsed Time */
	2u, /* 11 Remaining Time */
	4u, /* 12 Force On Belt + Power Output */
};

int treadmill_ftms_data_part(const struct radiant_ble_ftms_treadmill_data *d, unsigned int part,
			     uint8_t *buf, size_t cap)
{
	struct radiant_ble_ftms_treadmill_data p;
	uint16_t last_fields = 0u;
	size_t room;
	unsigned int n = 0u;
	unsigned int bit;
	int top;

	if (cap < TREADMILL_FTMS_PART_MIN_CAP) {
		return -ENOMEM;
	}

	/* The LAST part first: flags, speed, then whole fields taken from the
	 * end of the record while they fit. */
	room = cap - 2u - field_len[0];
	for (top = 12; top >= 1; top--) {
		if ((d->flags & (1u << top)) == 0u) {
			continue;
		}
		if (field_len[top] > room) {
			break;
		}
		room -= field_len[top];
		last_fields |= (uint16_t)(1u << top);
	}

	/* What is left (bits 1..top) goes in the parts before it, filled in
	 * record order. Walk them, counting parts, until `part` is reached. */
	bit = 1u;
	while ((int)bit <= top) {
		uint16_t fields = 0u;

		room = cap - 2u;
		for (; (int)bit <= top; bit++) {
			if ((d->flags & (1u << bit)) == 0u || (last_fields & (1u << bit)) != 0u) {
				continue;
			}
			if (field_len[bit] > room) {
				break;
			}
			room -= field_len[bit];
			fields |= (uint16_t)(1u << bit);
		}
		if (fields == 0u) {
			break; /* nothing left before the last part */
		}
		if (n == part) {
			p = *d;
			p.flags = (uint16_t)(fields | RADIANT_BLE_FTMS_TD_MORE_DATA);
			return radiant_ble_ftms_treadmill_data_encode(&p, buf, cap);
		}
		n++;
	}
	if (n == part) {
		p = *d;
		p.flags = last_fields; /* More Data clear: speed present */
		return radiant_ble_ftms_treadmill_data_encode(&p, buf, cap);
	}
	return 0;
}

int treadmill_ftms_data_encode(const struct treadmill_state *s,
			       struct treadmill_ftms_baseline *b, bool heart_rate, bool energy,
			       uint8_t *buf, size_t cap)
{
	struct radiant_ble_ftms_treadmill_data d;

	treadmill_ftms_data_fill(s, b, heart_rate, energy, &d);
	return radiant_ble_ftms_treadmill_data_encode(&d, buf, cap);
}
