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

int treadmill_ftms_data_encode(const struct treadmill_state *s,
			       struct treadmill_ftms_baseline *b, bool heart_rate,
			       uint8_t *buf, size_t cap)
{
	/* Bit 0 (More Data) CLEAR: Instantaneous Speed present. This machine
	 * has no ramp-angle sensor: "data not available". */
	struct radiant_ble_ftms_treadmill_data d = {
		.flags = RADIANT_BLE_FTMS_TD_TOTAL_DISTANCE | RADIANT_BLE_FTMS_TD_INCLINATION |
			 RADIANT_BLE_FTMS_TD_ELEVATION_GAIN | RADIANT_BLE_FTMS_TD_ELAPSED_TIME,
		.ramp_angle = RADIANT_BLE_FTMS_SINT16_UNKNOWN,
	};

	if (cap < (heart_rate ? 18u : 17u)) {
		return -ENOMEM;
	}
	if (heart_rate) {
		d.flags |= RADIANT_BLE_FTMS_TD_HEART_RATE;
		d.heart_rate_bpm = s->heart_rate_bpm;
	}
	d.speed = treadmill_ftms_speed_from_mm_s(s->belt_speed_mm_s);
	/* uint24 metres: the encoder sends the low 24 bits. */
	d.total_distance_m = (uint32_t)(since64(s->distance_mm, &b->distance_mm) / 1000u);
	d.inclination = treadmill_ftms_incline_from_fec(s->incline_centi_pct);
	d.pos_elevation = (uint16_t)((since32(s->pos_vertical_mm, &b->pos_vertical_mm) / 100u) &
				     0xFFFFu);
	d.neg_elevation = (uint16_t)((since32(s->neg_vertical_mm, &b->neg_vertical_mm) / 100u) &
				     0xFFFFu);
	d.elapsed_s = (uint16_t)((since32(s->elapsed_ms, &b->elapsed_ms) / 1000u) & 0xFFFFu);

	return radiant_ble_ftms_treadmill_data_encode(&d, buf, cap);
}
