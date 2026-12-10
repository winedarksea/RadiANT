/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_ftms_data.c - the FTMS Treadmill Data and Indoor Bike Data
 * encoders. Pure: no kernel, no Bluetooth host. See
 * <radiant/radiant_ble_ftms_data.h>.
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
