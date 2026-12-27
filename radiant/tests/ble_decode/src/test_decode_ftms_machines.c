/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The decoders for the four FTMS machine types no application here sends:
 * Cross Trainer Data (0x2ACE), Step Climber Data (0x2ACF), Stair Climber Data
 * (0x2AD0) and Rower Data (0x2AD1). Hand-built vectors: every field at once,
 * each field alone, truncation at every byte, RFU bits, the narrow Resistance
 * Level, and a record split across two notifications.
 *
 * What each record does differently is what a decoder copied from another one
 * gets wrong: 3 bytes of flags and a direction bit (cross trainer), two fields
 * behind the inverted bit 0 (rower, step climber), half strokes (rower), and a
 * stride count in the middle (stair climber).
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_decode.h>

#include "decode_util.h"

ZTEST_SUITE(radiant_ble_decode_machines, NULL, NULL, NULL, NULL, NULL);

struct field {
	uint32_t bit;
	size_t size;
};

/* Flags of `head` bytes, then a pattern up to len. */
static void fill(uint8_t *v, uint32_t flags, size_t head, size_t len)
{
	for (size_t k = 0; k < len; k++) {
		v[k] = (k < head) ? (uint8_t)(flags >> (8u * k)) : (uint8_t)(0x21u * k);
	}
}

/* ── Cross Trainer Data ─────────────────────────────────────────────────── */

static const uint8_t ctd_all[] = {
	0xFE, 0xFF, 0x00,             /* 3 bytes of flags: 1..14, backward */
	0xC0, 0x03,                   /* speed 9.60 km/h */
	0x84, 0x03,                   /* avg speed 9.00 km/h */
	0x56, 0x34, 0x12,             /* distance 0x123456 m */
	0x78, 0x00,                   /* 120 steps a minute */
	0xFF, 0xFF,                   /* average step rate: not available */
	0x2C, 0x01,                   /* 30.0 strides */
	0x0C, 0x00,                   /* +elevation 12 m */
	0x03, 0x00,                   /* -elevation 3 m */
	0xE7, 0xFF,                   /* inclination -2.5 % */
	0xFF, 0x7F,                   /* ramp angle: not available */
	0x3C, 0x00,                   /* resistance 6.0 (sint16) */
	0xFA, 0x00,                   /* power 250 W */
	0xFF, 0xFF,                   /* avg power -1 W */
	0x02, 0x01, 0x04, 0x03, 0x05, /* energy 0x0102 / 0x0304 / 5 kcal */
	0x8C,                         /* HR 140 */
	0x2D,                         /* MET 4.5 */
	0x10, 0x0E,                   /* elapsed 3600 s */
	0x58, 0x02,                   /* remaining 600 s */
};

static uint32_t ctd_present(const struct radiant_ble_dec_ftms_cross_trainer *m)
{
	uint32_t p = 0;

	p |= m->has_avg_speed ? RADIANT_BLE_DEC_CTD_AVG_SPEED : 0u;
	p |= m->has_distance ? RADIANT_BLE_DEC_CTD_DISTANCE : 0u;
	p |= m->has_step_rate ? RADIANT_BLE_DEC_CTD_STEP_RATE : 0u;
	p |= m->has_strides ? RADIANT_BLE_DEC_CTD_STRIDES : 0u;
	p |= m->has_elevation ? RADIANT_BLE_DEC_CTD_ELEVATION : 0u;
	p |= m->has_inclination ? RADIANT_BLE_DEC_CTD_INCLINATION : 0u;
	p |= m->has_resistance ? RADIANT_BLE_DEC_CTD_RESISTANCE : 0u;
	p |= m->has_power ? RADIANT_BLE_DEC_CTD_POWER : 0u;
	p |= m->has_avg_power ? RADIANT_BLE_DEC_CTD_AVG_POWER : 0u;
	p |= m->has_energy ? RADIANT_BLE_DEC_CTD_ENERGY : 0u;
	p |= m->has_heart_rate ? RADIANT_BLE_DEC_CTD_HEART_RATE : 0u;
	p |= m->has_met ? RADIANT_BLE_DEC_CTD_MET : 0u;
	p |= m->has_elapsed ? RADIANT_BLE_DEC_CTD_ELAPSED : 0u;
	p |= m->has_remaining ? RADIANT_BLE_DEC_CTD_REMAINING : 0u;
	return p;
}

static const struct field ctd_fields[] = {
	{ RADIANT_BLE_DEC_CTD_AVG_SPEED, 2 },
	{ RADIANT_BLE_DEC_CTD_DISTANCE, 3 },
	{ RADIANT_BLE_DEC_CTD_STEP_RATE, 4 },
	{ RADIANT_BLE_DEC_CTD_STRIDES, 2 },
	{ RADIANT_BLE_DEC_CTD_ELEVATION, 4 },
	{ RADIANT_BLE_DEC_CTD_INCLINATION, 4 },
	{ RADIANT_BLE_DEC_CTD_RESISTANCE, 2 },
	{ RADIANT_BLE_DEC_CTD_POWER, 2 },
	{ RADIANT_BLE_DEC_CTD_AVG_POWER, 2 },
	{ RADIANT_BLE_DEC_CTD_ENERGY, 5 },
	{ RADIANT_BLE_DEC_CTD_HEART_RATE, 1 },
	{ RADIANT_BLE_DEC_CTD_MET, 1 },
	{ RADIANT_BLE_DEC_CTD_ELAPSED, 2 },
	{ RADIANT_BLE_DEC_CTD_REMAINING, 2 },
};

ZTEST(radiant_ble_decode_machines, test_cross_trainer_every_field)
{
	struct radiant_ble_dec_ftms_cross_trainer m;

	zassert_equal(sizeof(ctd_all), 41);
	zassert_equal(radiant_ble_decode_ftms_cross_trainer(ctd_all, sizeof(ctd_all), &m), 41);
	zassert_equal(m.flags, 0xFFFE);
	zassert_false(m.more_data);
	zassert_true(m.backward);
	zassert_equal(ctd_present(&m), 0x7FFE);
	zassert_true(m.has_speed);
	zassert_equal(m.speed_centi_kph, 960);
	zassert_equal(m.avg_speed_centi_kph, 900);
	zassert_equal(m.distance_m, 0x123456u);
	zassert_equal(m.step_rate_spm, 120);
	zassert_equal(m.avg_step_rate_spm, 0xFFFF);
	zassert_equal(m.stride_tenths, 300);
	zassert_equal(m.pos_elevation_m, 12);
	zassert_equal(m.neg_elevation_m, 3);
	zassert_equal(m.inclination_tenth_pct, -25);
	zassert_equal(m.ramp_angle_tenth_deg, 0x7FFF);
	zassert_equal(m.resistance_tenths, 60);
	zassert_false(m.resistance_narrow);
	zassert_equal(m.power_w, 250);
	zassert_equal(m.avg_power_w, -1);
	zassert_true(m.has_energy);
	zassert_equal(m.energy.total_kcal, 0x0102);
	zassert_equal(m.energy.per_hour_kcal, 0x0304);
	zassert_equal(m.energy.per_minute_kcal, 5);
	zassert_true(m.has_heart_rate);
	zassert_equal(m.heart_rate_bpm, 140);
	zassert_true(m.has_met);
	zassert_equal(m.met_tenths, 45);
	zassert_true(m.has_elapsed);
	zassert_equal(m.elapsed_s, 3600);
	zassert_true(m.has_remaining);
	zassert_equal(m.remaining_s, 600);
	check_truncation_narrow(dec_ctd, ctd_all, sizeof(ctd_all), sizeof(m),
				sizeof(ctd_all) - 1u);
}

ZTEST(radiant_ble_decode_machines, test_cross_trainer_each_field_alone)
{
	struct radiant_ble_dec_ftms_cross_trainer m;

	/* More Data set, so each field is the only one. */
	for (size_t i = 0; i < ARRAY_SIZE(ctd_fields); i++) {
		uint32_t f = ctd_fields[i].bit | RADIANT_BLE_DEC_CTD_MORE_DATA;
		size_t len = 3u + ctd_fields[i].size;
		uint8_t v[16];

		fill(v, f, 3u, len);
		zassert_equal(radiant_ble_decode_ftms_cross_trainer(v, len, &m), (int)len,
			      "bit %#x", f);
		zassert_true(m.more_data);
		zassert_false(m.has_speed);
		zassert_equal(ctd_present(&m), ctd_fields[i].bit, "bit %#x", f);
		check_truncation_narrow(dec_ctd, v, len, sizeof(m),
					ctd_fields[i].bit == RADIANT_BLE_DEC_CTD_RESISTANCE
						? len - 1u
						: SIZE_MAX);
	}
}

ZTEST(radiant_ble_decode_machines, test_cross_trainer_split_record)
{
	/* The two notifications a deployed cross trainer splits its record
	 * into at the default MTU: 20 bytes (flags 0x00039F) and 16 bytes
	 * (flags 0x007C00). The layout is a published capture's (the
	 * flutter_ftms project's tests); the values are ours. */
	const uint8_t first[] = { 0x9F, 0x03, 0x00, 0x1B, 0x01, 0x21, 0x00, 0x00, 0x54, 0x00,
				  0x50, 0x00, 0x40, 0x01, 0x32, 0x00, 0x78, 0x00, 0x6E, 0x00 };
	const uint8_t last[] = { 0x00, 0x7C, 0x00, 0x20, 0x03, 0x02, 0x00, 0x2C,
				 0x01, 0x05, 0x82, 0x28, 0x2B, 0x00, 0xDD, 0x06 };
	struct radiant_ble_dec_ftms_cross_trainer m;

	zassert_equal(radiant_ble_decode_ftms_cross_trainer(first, sizeof(first), &m), 20);
	zassert_true(m.more_data);
	zassert_false(m.has_speed);
	zassert_false(m.backward);
	zassert_equal(m.avg_speed_centi_kph, 283);
	zassert_equal(m.distance_m, 33);
	zassert_equal(m.step_rate_spm, 84);
	zassert_equal(m.avg_step_rate_spm, 80);
	zassert_equal(m.stride_tenths, 320);
	zassert_equal(m.resistance_tenths, 50);
	zassert_equal(m.power_w, 120);
	zassert_equal(m.avg_power_w, 110);

	zassert_equal(radiant_ble_decode_ftms_cross_trainer(last, sizeof(last), &m), 16);
	zassert_false(m.more_data);
	zassert_true(m.has_speed);
	zassert_equal(m.speed_centi_kph, 800);
	zassert_equal(m.energy.total_kcal, 2);
	zassert_equal(m.energy.per_hour_kcal, 300);
	zassert_equal(m.energy.per_minute_kcal, 5);
	zassert_equal(m.heart_rate_bpm, 130);
	zassert_equal(m.met_tenths, 40);
	zassert_equal(m.elapsed_s, 43);
	zassert_equal(m.remaining_s, 1757);
}

ZTEST(radiant_ble_decode_machines, test_cross_trainer_uint8_resistance)
{
	/* The GSS's uint8 x10: 5 is level 50, so 500 tenths. Then power. */
	const uint8_t v[] = { 0x80, 0x01, 0x00, 0xC0, 0x03, 0x05, 0xC8, 0x00 };
	struct radiant_ble_dec_ftms_cross_trainer m;

	zassert_equal(radiant_ble_decode_ftms_cross_trainer(v, sizeof(v), &m), (int)sizeof(v));
	zassert_true(m.resistance_narrow);
	zassert_equal(m.resistance_tenths, 500);
	zassert_equal(m.power_w, 200);
	zassert_equal(radiant_ble_decode_ftms_cross_trainer(v, sizeof(v) - 1u, &m), -EMSGSIZE);
	zassert_false(m.has_resistance || m.has_speed);
}

/* ── Step Climber Data ──────────────────────────────────────────────────── */

static const uint8_t step_all[] = {
	0xFE, 0x01,                   /* flags: bit 0 clear, 1..8 set */
	0x0E, 0x00,                   /* 14 floors */
	0x5E, 0x01,                   /* 350 steps */
	0x5A, 0x00,                   /* 90 steps a minute */
	0x55, 0x00,                   /* average 85 */
	0x2A, 0x00,                   /* +elevation 42 m */
	0x02, 0x01, 0x04, 0x03, 0x05, /* energy 0x0102 / 0x0304 / 5 kcal */
	0x8C,                         /* HR 140 */
	0x2D,                         /* MET 4.5 */
	0x10, 0x0E,                   /* elapsed 3600 s */
	0x58, 0x02,                   /* remaining 600 s */
};

static uint32_t step_present(const struct radiant_ble_dec_ftms_step_climber *m)
{
	uint32_t p = 0;

	p |= m->has_step_rate ? RADIANT_BLE_DEC_STEP_STEP_RATE : 0u;
	p |= m->has_avg_step_rate ? RADIANT_BLE_DEC_STEP_AVG_RATE : 0u;
	p |= m->has_elevation ? RADIANT_BLE_DEC_STEP_ELEVATION : 0u;
	p |= m->has_energy ? RADIANT_BLE_DEC_STEP_ENERGY : 0u;
	p |= m->has_heart_rate ? RADIANT_BLE_DEC_STEP_HEART_RATE : 0u;
	p |= m->has_met ? RADIANT_BLE_DEC_STEP_MET : 0u;
	p |= m->has_elapsed ? RADIANT_BLE_DEC_STEP_ELAPSED : 0u;
	p |= m->has_remaining ? RADIANT_BLE_DEC_STEP_REMAINING : 0u;
	return p;
}

static const struct field step_fields[] = {
	{ RADIANT_BLE_DEC_STEP_STEP_RATE, 2 },
	{ RADIANT_BLE_DEC_STEP_AVG_RATE, 2 },
	{ RADIANT_BLE_DEC_STEP_ELEVATION, 2 },
	{ RADIANT_BLE_DEC_STEP_ENERGY, 5 },
	{ RADIANT_BLE_DEC_STEP_HEART_RATE, 1 },
	{ RADIANT_BLE_DEC_STEP_MET, 1 },
	{ RADIANT_BLE_DEC_STEP_ELAPSED, 2 },
	{ RADIANT_BLE_DEC_STEP_REMAINING, 2 },
};

ZTEST(radiant_ble_decode_machines, test_step_climber_every_field)
{
	struct radiant_ble_dec_ftms_step_climber m;

	zassert_equal(sizeof(step_all), 23);
	zassert_equal(radiant_ble_decode_ftms_step_climber(step_all, sizeof(step_all), &m), 23);
	zassert_equal(m.flags, 0x01FE);
	zassert_false(m.more_data);
	zassert_equal(step_present(&m), 0x01FE);
	zassert_true(m.has_floors);
	zassert_equal(m.floors, 14);
	zassert_equal(m.step_count, 350);
	zassert_equal(m.step_rate_spm, 90);
	zassert_equal(m.avg_step_rate_spm, 85);
	zassert_equal(m.pos_elevation_m, 42);
	zassert_true(m.has_energy);
	zassert_equal(m.energy.total_kcal, 0x0102);
	zassert_equal(m.energy.per_hour_kcal, 0x0304);
	zassert_equal(m.energy.per_minute_kcal, 5);
	zassert_true(m.has_heart_rate);
	zassert_equal(m.heart_rate_bpm, 140);
	zassert_true(m.has_met);
	zassert_equal(m.met_tenths, 45);
	zassert_true(m.has_elapsed);
	zassert_equal(m.elapsed_s, 3600);
	zassert_true(m.has_remaining);
	zassert_equal(m.remaining_s, 600);
	check_truncation(dec_step, step_all, sizeof(step_all), sizeof(m));
}

ZTEST(radiant_ble_decode_machines, test_step_climber_each_field_alone)
{
	struct radiant_ble_dec_ftms_step_climber m;

	/* More Data set, so each field is the only one. */
	for (size_t i = 0; i < ARRAY_SIZE(step_fields); i++) {
		uint32_t f = step_fields[i].bit | RADIANT_BLE_DEC_STEP_MORE_DATA;
		size_t len = 2u + step_fields[i].size;
		uint8_t v[16];

		fill(v, f, 2u, len);
		zassert_equal(radiant_ble_decode_ftms_step_climber(v, len, &m), (int)len,
			      "bit %#x", f);
		zassert_true(m.more_data);
		zassert_false(m.has_floors);
		zassert_equal(step_present(&m), step_fields[i].bit, "bit %#x", f);
		check_truncation(dec_step, v, len, sizeof(m));
	}
}

/* ── Stair Climber Data ─────────────────────────────────────────────────── */

static const uint8_t stair_all[] = {
	0xFE, 0x03,                   /* flags: bit 0 clear, 1..9 set */
	0x0E, 0x00,                   /* 14 floors */
	0x5A, 0x00,                   /* 90 steps a minute */
	0x55, 0x00,                   /* average 85 */
	0x2A, 0x00,                   /* +elevation 42 m */
	0xAF, 0x00,                   /* 175 strides */
	0x02, 0x01, 0x04, 0x03, 0x05, /* energy 0x0102 / 0x0304 / 5 kcal */
	0x8C,                         /* HR 140 */
	0x2D,                         /* MET 4.5 */
	0x10, 0x0E,                   /* elapsed 3600 s */
	0x58, 0x02,                   /* remaining 600 s */
};

static uint32_t stair_present(const struct radiant_ble_dec_ftms_stair_climber *m)
{
	uint32_t p = 0;

	p |= m->has_step_rate ? RADIANT_BLE_DEC_STAIR_STEP_RATE : 0u;
	p |= m->has_avg_step_rate ? RADIANT_BLE_DEC_STAIR_AVG_RATE : 0u;
	p |= m->has_elevation ? RADIANT_BLE_DEC_STAIR_ELEVATION : 0u;
	p |= m->has_strides ? RADIANT_BLE_DEC_STAIR_STRIDES : 0u;
	p |= m->has_energy ? RADIANT_BLE_DEC_STAIR_ENERGY : 0u;
	p |= m->has_heart_rate ? RADIANT_BLE_DEC_STAIR_HEART_RATE : 0u;
	p |= m->has_met ? RADIANT_BLE_DEC_STAIR_MET : 0u;
	p |= m->has_elapsed ? RADIANT_BLE_DEC_STAIR_ELAPSED : 0u;
	p |= m->has_remaining ? RADIANT_BLE_DEC_STAIR_REMAINING : 0u;
	return p;
}

static const struct field stair_fields[] = {
	{ RADIANT_BLE_DEC_STAIR_STEP_RATE, 2 },
	{ RADIANT_BLE_DEC_STAIR_AVG_RATE, 2 },
	{ RADIANT_BLE_DEC_STAIR_ELEVATION, 2 },
	{ RADIANT_BLE_DEC_STAIR_STRIDES, 2 },
	{ RADIANT_BLE_DEC_STAIR_ENERGY, 5 },
	{ RADIANT_BLE_DEC_STAIR_HEART_RATE, 1 },
	{ RADIANT_BLE_DEC_STAIR_MET, 1 },
	{ RADIANT_BLE_DEC_STAIR_ELAPSED, 2 },
	{ RADIANT_BLE_DEC_STAIR_REMAINING, 2 },
};

ZTEST(radiant_ble_decode_machines, test_stair_climber_every_field)
{
	struct radiant_ble_dec_ftms_stair_climber m;

	zassert_equal(sizeof(stair_all), 23);
	zassert_equal(radiant_ble_decode_ftms_stair_climber(stair_all, sizeof(stair_all), &m),
		      23);
	zassert_equal(m.flags, 0x03FE);
	zassert_false(m.more_data);
	zassert_equal(stair_present(&m), 0x03FE);
	zassert_true(m.has_floors);
	zassert_equal(m.floors, 14);
	zassert_equal(m.step_rate_spm, 90);
	zassert_equal(m.avg_step_rate_spm, 85);
	zassert_equal(m.pos_elevation_m, 42);
	zassert_equal(m.stride_count, 175);
	zassert_true(m.has_energy);
	zassert_equal(m.energy.total_kcal, 0x0102);
	zassert_equal(m.energy.per_hour_kcal, 0x0304);
	zassert_equal(m.energy.per_minute_kcal, 5);
	zassert_true(m.has_heart_rate);
	zassert_equal(m.heart_rate_bpm, 140);
	zassert_true(m.has_met);
	zassert_equal(m.met_tenths, 45);
	zassert_true(m.has_elapsed);
	zassert_equal(m.elapsed_s, 3600);
	zassert_true(m.has_remaining);
	zassert_equal(m.remaining_s, 600);
	check_truncation(dec_stair, stair_all, sizeof(stair_all), sizeof(m));
}

ZTEST(radiant_ble_decode_machines, test_stair_climber_each_field_alone)
{
	struct radiant_ble_dec_ftms_stair_climber m;

	/* More Data set, so each field is the only one. */
	for (size_t i = 0; i < ARRAY_SIZE(stair_fields); i++) {
		uint32_t f = stair_fields[i].bit | RADIANT_BLE_DEC_STAIR_MORE_DATA;
		size_t len = 2u + stair_fields[i].size;
		uint8_t v[16];

		fill(v, f, 2u, len);
		zassert_equal(radiant_ble_decode_ftms_stair_climber(v, len, &m), (int)len,
			      "bit %#x", f);
		zassert_true(m.more_data);
		zassert_false(m.has_floors);
		zassert_equal(stair_present(&m), stair_fields[i].bit, "bit %#x", f);
		check_truncation(dec_stair, v, len, sizeof(m));
	}
}

/* ── Rower Data ─────────────────────────────────────────────────────────── */

static const uint8_t rwd_all[] = {
	0xFE, 0x1F,                   /* flags: bit 0 clear, 1..12 set */
	0x39,                         /* 28.5 strokes a minute */
	0xF0, 0x00,                   /* 240 strokes */
	0x34,                         /* average 26 */
	0x56, 0x34, 0x12,             /* distance 0x123456 m */
	0x7D, 0x00,                   /* pace 125 s / 500 m */
	0x82, 0x00,                   /* avg pace 130 s / 500 m */
	0xFA, 0x00,                   /* power 250 W */
	0xFF, 0xFF,                   /* avg power -1 W */
	0x07, 0x00,                   /* resistance level 7 (sint16) */
	0x02, 0x01, 0x04, 0x03, 0x05, /* energy 0x0102 / 0x0304 / 5 kcal */
	0x8C,                         /* HR 140 */
	0x2D,                         /* MET 4.5 */
	0x10, 0x0E,                   /* elapsed 3600 s */
	0x58, 0x02,                   /* remaining 600 s */
};

static uint32_t rwd_present(const struct radiant_ble_dec_ftms_rower *m)
{
	uint32_t p = 0;

	p |= m->has_avg_stroke_rate ? RADIANT_BLE_DEC_RWD_AVG_RATE : 0u;
	p |= m->has_distance ? RADIANT_BLE_DEC_RWD_DISTANCE : 0u;
	p |= m->has_pace ? RADIANT_BLE_DEC_RWD_PACE : 0u;
	p |= m->has_avg_pace ? RADIANT_BLE_DEC_RWD_AVG_PACE : 0u;
	p |= m->has_power ? RADIANT_BLE_DEC_RWD_POWER : 0u;
	p |= m->has_avg_power ? RADIANT_BLE_DEC_RWD_AVG_POWER : 0u;
	p |= m->has_resistance ? RADIANT_BLE_DEC_RWD_RESISTANCE : 0u;
	p |= m->has_energy ? RADIANT_BLE_DEC_RWD_ENERGY : 0u;
	p |= m->has_heart_rate ? RADIANT_BLE_DEC_RWD_HEART_RATE : 0u;
	p |= m->has_met ? RADIANT_BLE_DEC_RWD_MET : 0u;
	p |= m->has_elapsed ? RADIANT_BLE_DEC_RWD_ELAPSED : 0u;
	p |= m->has_remaining ? RADIANT_BLE_DEC_RWD_REMAINING : 0u;
	return p;
}

static const struct field rwd_fields[] = {
	{ RADIANT_BLE_DEC_RWD_AVG_RATE, 1 },
	{ RADIANT_BLE_DEC_RWD_DISTANCE, 3 },
	{ RADIANT_BLE_DEC_RWD_PACE, 2 },
	{ RADIANT_BLE_DEC_RWD_AVG_PACE, 2 },
	{ RADIANT_BLE_DEC_RWD_POWER, 2 },
	{ RADIANT_BLE_DEC_RWD_AVG_POWER, 2 },
	{ RADIANT_BLE_DEC_RWD_RESISTANCE, 2 },
	{ RADIANT_BLE_DEC_RWD_ENERGY, 5 },
	{ RADIANT_BLE_DEC_RWD_HEART_RATE, 1 },
	{ RADIANT_BLE_DEC_RWD_MET, 1 },
	{ RADIANT_BLE_DEC_RWD_ELAPSED, 2 },
	{ RADIANT_BLE_DEC_RWD_REMAINING, 2 },
};

ZTEST(radiant_ble_decode_machines, test_rower_every_field)
{
	struct radiant_ble_dec_ftms_rower m;

	zassert_equal(sizeof(rwd_all), 30);
	zassert_equal(radiant_ble_decode_ftms_rower(rwd_all, sizeof(rwd_all), &m), 30);
	zassert_equal(m.flags, 0x1FFE);
	zassert_false(m.more_data);
	zassert_equal(rwd_present(&m), 0x1FFE);
	zassert_true(m.has_stroke);
	zassert_equal(m.stroke_rate_half_spm, 57);
	zassert_equal(m.stroke_count, 240);
	zassert_equal(m.avg_stroke_rate_half_spm, 52);
	zassert_equal(m.distance_m, 0x123456u);
	zassert_equal(m.pace_s_per_500m, 125);
	zassert_equal(m.avg_pace_s_per_500m, 130);
	zassert_equal(m.power_w, 250);
	zassert_equal(m.avg_power_w, -1);
	zassert_equal(m.resistance, 7);
	zassert_false(m.resistance_narrow);
	zassert_true(m.has_energy);
	zassert_equal(m.energy.total_kcal, 0x0102);
	zassert_equal(m.energy.per_hour_kcal, 0x0304);
	zassert_equal(m.energy.per_minute_kcal, 5);
	zassert_true(m.has_heart_rate);
	zassert_equal(m.heart_rate_bpm, 140);
	zassert_true(m.has_met);
	zassert_equal(m.met_tenths, 45);
	zassert_true(m.has_elapsed);
	zassert_equal(m.elapsed_s, 3600);
	zassert_true(m.has_remaining);
	zassert_equal(m.remaining_s, 600);
	check_truncation_narrow(dec_rwd, rwd_all, sizeof(rwd_all), sizeof(m),
				sizeof(rwd_all) - 1u);
}

ZTEST(radiant_ble_decode_machines, test_rower_each_field_alone)
{
	struct radiant_ble_dec_ftms_rower m;

	/* More Data set, so each field is the only one. */
	for (size_t i = 0; i < ARRAY_SIZE(rwd_fields); i++) {
		uint32_t f = rwd_fields[i].bit | RADIANT_BLE_DEC_RWD_MORE_DATA;
		size_t len = 2u + rwd_fields[i].size;
		uint8_t v[16];

		fill(v, f, 2u, len);
		zassert_equal(radiant_ble_decode_ftms_rower(v, len, &m), (int)len,
			      "bit %#x", f);
		zassert_true(m.more_data);
		zassert_false(m.has_stroke);
		zassert_equal(rwd_present(&m), rwd_fields[i].bit, "bit %#x", f);
		check_truncation_narrow(dec_rwd, v, len, sizeof(m),
					rwd_fields[i].bit == RADIANT_BLE_DEC_RWD_RESISTANCE
						? len - 1u
						: SIZE_MAX);
	}
}

ZTEST(radiant_ble_decode_machines, test_rower_uint8_resistance)
{
	/* The GSS's uint8 x10: 5 is level 50. Then heart rate. */
	const uint8_t v[] = { 0x80, 0x02, 0x38, 0xF0, 0x00, 0x05, 0x8C };
	struct radiant_ble_dec_ftms_rower m;

	zassert_equal(radiant_ble_decode_ftms_rower(v, sizeof(v), &m), (int)sizeof(v));
	zassert_true(m.resistance_narrow);
	zassert_equal(m.resistance, 50);
	zassert_equal(m.heart_rate_bpm, 140);
	zassert_equal(radiant_ble_decode_ftms_rower(v, sizeof(v) - 1u, &m), -EMSGSIZE);
	zassert_false(m.has_resistance || m.has_stroke);
}

/* ── All four ───────────────────────────────────────────────────────────── */

ZTEST(radiant_ble_decode_machines, test_rfu_and_trailing_ignored)
{
	/* Every RFU bit, More Data, and two bytes nobody declared. */
	const uint8_t ctd[] = { 0x01, 0x00, 0xFF, 0x99, 0x99 };
	const uint8_t step[] = { 0x01, 0xFE, 0x99, 0x99 };
	const uint8_t stair[] = { 0x01, 0xFC, 0x99, 0x99 };
	const uint8_t rwd[] = { 0x01, 0xE0, 0x99, 0x99 };
	union any_dec m;

	zassert_equal(dec_ctd(ctd, sizeof(ctd), &m), 3);
	zassert_equal(m.ctd.flags, 0xFF0001);
	zassert_equal(ctd_present(&m.ctd), 0);
	zassert_false(m.ctd.has_speed || m.ctd.backward);
	zassert_equal(dec_step(step, sizeof(step), &m), 2);
	zassert_equal(step_present(&m.step), 0);
	zassert_false(m.step.has_floors);
	zassert_equal(dec_stair(stair, sizeof(stair), &m), 2);
	zassert_equal(stair_present(&m.stair), 0);
	zassert_false(m.stair.has_floors);
	zassert_equal(dec_rwd(rwd, sizeof(rwd), &m), 2);
	zassert_equal(rwd_present(&m.rwd), 0);
	zassert_false(m.rwd.has_stroke);
}

ZTEST(radiant_ble_decode_machines, test_null_output)
{
	zassert_equal(radiant_ble_decode_ftms_cross_trainer(ctd_all, 5, NULL), -EINVAL);
	zassert_equal(radiant_ble_decode_ftms_step_climber(step_all, 6, NULL), -EINVAL);
	zassert_equal(radiant_ble_decode_ftms_stair_climber(stair_all, 4, NULL), -EINVAL);
	zassert_equal(radiant_ble_decode_ftms_rower(rwd_all, 5, NULL), -EINVAL);
}
