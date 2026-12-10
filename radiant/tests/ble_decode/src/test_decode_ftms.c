/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * radiant_ble_decode_ftms_bike() (Indoor Bike Data 0x2AD2, GSS 3.127) and
 * radiant_ble_decode_ftms_treadmill() (Treadmill Data 0x2ACD, GSS 3.241):
 * the inverted bit 0 ("More Data": clear = Instantaneous Speed present), every
 * field alone and all together, the sint16 and uint24 fields, the multi-field
 * flags (Expended Energy, Inclination + Ramp Angle, the elevation pair, Force
 * on Belt + Power Output), RFU bits and truncation at every byte.
 *
 * The app-layout vectors are the bytes apps/treadmill (treadmill_ftms_data.c)
 * and apps/smart_trainer (trainer_equip_ibd_encode) send today, built by hand.
 * ROUND TRIP against those encoders waits for them to move into the module
 * (wip/ble-5); the cases go in the section at the end.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_decode.h>

#include "decode_util.h"

ZTEST_SUITE(radiant_ble_decode_ftms, NULL, NULL, NULL, NULL, NULL);

/* ── Indoor Bike Data ───────────────────────────────────────────────────── */

static const uint8_t ibd_all[] = {
	0xFE, 0x1F,                   /* flags: bit 0 clear, 1..12 set */
	0xC4, 0x09,                   /* speed 25.00 km/h */
	0x98, 0x08,                   /* avg speed 22.00 km/h */
	0xB4, 0x00,                   /* cadence 90 rpm */
	0xAA, 0x00,                   /* avg cadence 85 rpm */
	0x56, 0x34, 0x12,             /* distance 0x123456 m */
	0x07, 0x00,                   /* resistance level 7 (sint16) */
	0xFA, 0x00,                   /* power 250 W */
	0xFF, 0xFF,                   /* avg power -1 W */
	0x02, 0x01, 0x04, 0x03, 0x05, /* energy 0x0102 / 0x0304 / 5 kcal */
	0x8C,                         /* HR 140 */
	0x2D,                         /* MET 4.5 */
	0x10, 0x0E,                   /* elapsed 3600 s */
	0xFF, 0xFF,                   /* remaining 0xFFFF */
};

ZTEST(radiant_ble_decode_ftms, test_bike_speed_only)
{
	const uint8_t v[] = { 0x00, 0x00, 0xC4, 0x09 };
	struct radiant_ble_dec_ftms_bike m;

	zassert_equal(radiant_ble_decode_ftms_bike(v, sizeof(v), &m), 4);
	zassert_false(m.more_data);
	zassert_true(m.has_speed);
	zassert_equal(m.speed_centi_kph, 2500);
	zassert_false(m.has_power || m.has_cadence || m.has_distance);
	check_truncation(dec_bike, v, sizeof(v), sizeof(m));
}

ZTEST(radiant_ble_decode_ftms, test_bike_more_data_no_speed)
{
	/* Bit 0 SET: no speed. Flags alone are a valid record. */
	const uint8_t v[] = { 0x01, 0x00 };
	struct radiant_ble_dec_ftms_bike m;

	zassert_equal(radiant_ble_decode_ftms_bike(v, sizeof(v), &m), 2);
	zassert_true(m.more_data);
	zassert_false(m.has_speed);
}

ZTEST(radiant_ble_decode_ftms, test_bike_every_field)
{
	struct radiant_ble_dec_ftms_bike m;

	zassert_equal(sizeof(ibd_all), 30);
	zassert_equal(radiant_ble_decode_ftms_bike(ibd_all, sizeof(ibd_all), &m), 30);
	zassert_equal(m.flags, 0x1FFE);
	zassert_true(m.has_speed);
	zassert_equal(m.speed_centi_kph, 2500);
	zassert_true(m.has_avg_speed);
	zassert_equal(m.avg_speed_centi_kph, 2200);
	zassert_true(m.has_cadence);
	zassert_equal(m.cadence_half_rpm, 180);
	zassert_true(m.has_avg_cadence);
	zassert_equal(m.avg_cadence_half_rpm, 170);
	zassert_true(m.has_distance);
	zassert_equal(m.distance_m, 0x123456u);
	zassert_true(m.has_resistance);
	zassert_equal(m.resistance, 7);
	zassert_true(m.has_power);
	zassert_equal(m.power_w, 250);
	zassert_true(m.has_avg_power);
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
	zassert_equal(m.remaining_s, 0xFFFF);
	check_truncation_narrow(dec_bike, ibd_all, sizeof(ibd_all), sizeof(m),
				sizeof(ibd_all) - 1u);
}

static uint16_t bike_present(const struct radiant_ble_dec_ftms_bike *m)
{
	uint16_t p = 0;

	p |= m->has_avg_speed ? RADIANT_BLE_DEC_IBD_AVG_SPEED : 0u;
	p |= m->has_cadence ? RADIANT_BLE_DEC_IBD_CADENCE : 0u;
	p |= m->has_avg_cadence ? RADIANT_BLE_DEC_IBD_AVG_CADENCE : 0u;
	p |= m->has_distance ? RADIANT_BLE_DEC_IBD_DISTANCE : 0u;
	p |= m->has_resistance ? RADIANT_BLE_DEC_IBD_RESISTANCE : 0u;
	p |= m->has_power ? RADIANT_BLE_DEC_IBD_POWER : 0u;
	p |= m->has_avg_power ? RADIANT_BLE_DEC_IBD_AVG_POWER : 0u;
	p |= m->has_energy ? RADIANT_BLE_DEC_IBD_ENERGY : 0u;
	p |= m->has_heart_rate ? RADIANT_BLE_DEC_IBD_HEART_RATE : 0u;
	p |= m->has_met ? RADIANT_BLE_DEC_IBD_MET : 0u;
	p |= m->has_elapsed ? RADIANT_BLE_DEC_IBD_ELAPSED : 0u;
	p |= m->has_remaining ? RADIANT_BLE_DEC_IBD_REMAINING : 0u;
	return p;
}

ZTEST(radiant_ble_decode_ftms, test_bike_each_field_alone)
{
	/* With More Data set (no speed), so each field is the only one. */
	static const struct {
		uint16_t bit;
		size_t size;
	} fields[] = {
		{ RADIANT_BLE_DEC_IBD_AVG_SPEED, 2 },  { RADIANT_BLE_DEC_IBD_CADENCE, 2 },
		{ RADIANT_BLE_DEC_IBD_AVG_CADENCE, 2 }, { RADIANT_BLE_DEC_IBD_DISTANCE, 3 },
		{ RADIANT_BLE_DEC_IBD_RESISTANCE, 2 }, { RADIANT_BLE_DEC_IBD_POWER, 2 },
		{ RADIANT_BLE_DEC_IBD_AVG_POWER, 2 },  { RADIANT_BLE_DEC_IBD_ENERGY, 5 },
		{ RADIANT_BLE_DEC_IBD_HEART_RATE, 1 }, { RADIANT_BLE_DEC_IBD_MET, 1 },
		{ RADIANT_BLE_DEC_IBD_ELAPSED, 2 },    { RADIANT_BLE_DEC_IBD_REMAINING, 2 },
	};
	struct radiant_ble_dec_ftms_bike m;

	for (size_t i = 0; i < ARRAY_SIZE(fields); i++) {
		uint16_t f = fields[i].bit | RADIANT_BLE_DEC_IBD_MORE_DATA;
		uint8_t v[16] = { (uint8_t)f, (uint8_t)(f >> 8) };
		size_t len = 2u + fields[i].size;

		for (size_t k = 2; k < len; k++) {
			v[k] = (uint8_t)(0x21u * k);
		}
		zassert_equal(radiant_ble_decode_ftms_bike(v, len, &m), (int)len, "bit %#x",
			      fields[i].bit);
		zassert_false(m.has_speed);
		zassert_equal(bike_present(&m), fields[i].bit, "bit %#x", fields[i].bit);
		check_truncation_narrow(dec_bike, v, len, sizeof(m),
					fields[i].bit == RADIANT_BLE_DEC_IBD_RESISTANCE ? len - 1u
											    : SIZE_MAX);
	}
}

ZTEST(radiant_ble_decode_ftms, test_bike_smart_trainer_layout)
{
	/* apps/smart_trainer's record without the resistance field: speed,
	 * cadence, distance, power, elapsed (flags 0x0854, 13 bytes). 32.40
	 * km/h, 92 rpm, 5000 m, 215 W, 600 s. */
	const uint8_t v[] = { 0x54, 0x08, 0xA8, 0x0C, 0xB8, 0x00, 0x88, 0x13, 0x00,
			      0xD7, 0x00, 0x58, 0x02 };
	struct radiant_ble_dec_ftms_bike m;

	zassert_equal(radiant_ble_decode_ftms_bike(v, sizeof(v), &m), 13);
	zassert_equal(m.speed_centi_kph, 3240);
	zassert_equal(m.cadence_half_rpm, 184);
	zassert_equal(m.distance_m, 5000);
	zassert_false(m.has_resistance);
	zassert_equal(m.power_w, 215);
	zassert_equal(m.elapsed_s, 600);
	zassert_false(m.has_avg_speed || m.has_energy || m.has_heart_rate);
	check_truncation(dec_bike, v, sizeof(v), sizeof(m));
}

ZTEST(radiant_ble_decode_ftms, test_bike_smart_trainer_record_with_resistance)
{
	/* The bytes apps/smart_trainer sends today (flags 0x0874, 15 bytes):
	 * Resistance Level as sint16 (level 12 = 0x0C 0x00), as FTMS 1.0 and
	 * deployed devices send it. Every later field stays aligned. */
	const uint8_t v[] = { 0x74, 0x08, 0xA8, 0x0C, 0xB8, 0x00, 0x88, 0x13, 0x00,
			      0x0C, 0x00, 0xD7, 0x00, 0x58, 0x02 };
	struct radiant_ble_dec_ftms_bike m;

	zassert_equal(radiant_ble_decode_ftms_bike(v, sizeof(v), &m), 15);
	zassert_equal(m.speed_centi_kph, 3240);
	zassert_equal(m.distance_m, 5000);
	zassert_true(m.has_resistance);
	zassert_equal(m.resistance, 12);
	zassert_equal(m.power_w, 215);
	zassert_equal(m.elapsed_s, 600);
	check_truncation_narrow(dec_bike, v, sizeof(v), sizeof(m), sizeof(v) - 1u);

	/* A negative level. */
	const uint8_t neg[] = { 0x21, 0x00, 0xFE, 0xFF };
	zassert_equal(radiant_ble_decode_ftms_bike(neg, sizeof(neg), &m), 4);
	zassert_equal(m.resistance, -2);
}

ZTEST(radiant_ble_decode_ftms, test_bike_rfu_and_trailing_ignored)
{
	const uint8_t v[] = { 0x01, 0xE0, 0x99, 0x99 };
	struct radiant_ble_dec_ftms_bike m;

	zassert_equal(radiant_ble_decode_ftms_bike(v, sizeof(v), &m), 2);
	zassert_equal(m.flags, 0xE001);
	zassert_equal(bike_present(&m), 0);
	zassert_false(m.has_speed);
}

/* ── Treadmill Data ─────────────────────────────────────────────────────── */

static const uint8_t tmd_all[] = {
	0xFE, 0x1F,                   /* flags: bit 0 clear, 1..12 set */
	0xE8, 0x03,                   /* speed 10.00 km/h */
	0x84, 0x03,                   /* avg speed 9.00 km/h */
	0x0C, 0x0B, 0x0A,             /* distance 0x0A0B0C m */
	0xF1, 0xFF,                   /* inclination -1.5 % */
	0xFF, 0x7F,                   /* ramp angle 0x7FFF (not supported) */
	0x7B, 0x00,                   /* +elevation 12.3 m */
	0xC8, 0x01,                   /* -elevation 45.6 m */
	0x96, 0x00,                   /* pace 150 s / 500 m */
	0xA5, 0x00,                   /* avg pace 165 s / 500 m */
	0x02, 0x01, 0x04, 0x03, 0x05, /* energy */
	0x96,                         /* HR 150 */
	0x63,                         /* MET 9.9 */
	0x08, 0x07,                   /* elapsed 1800 s */
	0x58, 0x02,                   /* remaining 600 s */
	0xEC, 0xFF,                   /* force on belt -20 N */
	0x2C, 0x01,                   /* power 300 W */
};

ZTEST(radiant_ble_decode_ftms, test_treadmill_every_field)
{
	struct radiant_ble_dec_ftms_treadmill m;

	zassert_equal(sizeof(tmd_all), 36);
	zassert_equal(radiant_ble_decode_ftms_treadmill(tmd_all, sizeof(tmd_all), &m), 36);
	zassert_equal(m.flags, 0x1FFE);
	zassert_false(m.more_data);
	zassert_true(m.has_speed);
	zassert_equal(m.speed_centi_kph, 1000);
	zassert_true(m.has_avg_speed);
	zassert_equal(m.avg_speed_centi_kph, 900);
	zassert_true(m.has_distance);
	zassert_equal(m.distance_m, 0x0A0B0Cu);
	zassert_true(m.has_inclination);
	zassert_equal(m.inclination_tenth_pct, -15);
	zassert_equal(m.ramp_angle_tenth_deg, 0x7FFF);
	zassert_true(m.has_elevation);
	zassert_equal(m.pos_elevation_dm, 123);
	zassert_equal(m.neg_elevation_dm, 456);
	zassert_true(m.has_pace);
	zassert_equal(m.pace_s_per_500m, 150);
	zassert_true(m.has_avg_pace);
	zassert_equal(m.avg_pace_s_per_500m, 165);
	zassert_true(m.has_energy);
	zassert_equal(m.energy.total_kcal, 0x0102);
	zassert_equal(m.energy.per_hour_kcal, 0x0304);
	zassert_equal(m.energy.per_minute_kcal, 5);
	zassert_true(m.has_heart_rate);
	zassert_equal(m.heart_rate_bpm, 150);
	zassert_true(m.has_met);
	zassert_equal(m.met_tenths, 99);
	zassert_true(m.has_elapsed);
	zassert_equal(m.elapsed_s, 1800);
	zassert_true(m.has_remaining);
	zassert_equal(m.remaining_s, 600);
	zassert_true(m.has_force_power);
	zassert_equal(m.force_on_belt_n, -20);
	zassert_equal(m.power_w, 300);
	check_truncation_narrow(dec_tmd, tmd_all, sizeof(tmd_all), sizeof(m),
				sizeof(tmd_all) - 2u);
}

static uint16_t tmd_present(const struct radiant_ble_dec_ftms_treadmill *m)
{
	uint16_t p = 0;

	p |= m->has_avg_speed ? RADIANT_BLE_DEC_TMD_AVG_SPEED : 0u;
	p |= m->has_distance ? RADIANT_BLE_DEC_TMD_DISTANCE : 0u;
	p |= m->has_inclination ? RADIANT_BLE_DEC_TMD_INCLINATION : 0u;
	p |= m->has_elevation ? RADIANT_BLE_DEC_TMD_ELEVATION : 0u;
	p |= m->has_pace ? RADIANT_BLE_DEC_TMD_PACE : 0u;
	p |= m->has_avg_pace ? RADIANT_BLE_DEC_TMD_AVG_PACE : 0u;
	p |= m->has_energy ? RADIANT_BLE_DEC_TMD_ENERGY : 0u;
	p |= m->has_heart_rate ? RADIANT_BLE_DEC_TMD_HEART_RATE : 0u;
	p |= m->has_met ? RADIANT_BLE_DEC_TMD_MET : 0u;
	p |= m->has_elapsed ? RADIANT_BLE_DEC_TMD_ELAPSED : 0u;
	p |= m->has_remaining ? RADIANT_BLE_DEC_TMD_REMAINING : 0u;
	p |= m->has_force_power ? RADIANT_BLE_DEC_TMD_FORCE_POWER : 0u;
	return p;
}

ZTEST(radiant_ble_decode_ftms, test_treadmill_each_field_alone)
{
	static const struct {
		uint16_t bit;
		size_t size;
	} fields[] = {
		{ RADIANT_BLE_DEC_TMD_AVG_SPEED, 2 },   { RADIANT_BLE_DEC_TMD_DISTANCE, 3 },
		{ RADIANT_BLE_DEC_TMD_INCLINATION, 4 }, { RADIANT_BLE_DEC_TMD_ELEVATION, 4 },
		{ RADIANT_BLE_DEC_TMD_PACE, 2 },        { RADIANT_BLE_DEC_TMD_AVG_PACE, 2 },
		{ RADIANT_BLE_DEC_TMD_ENERGY, 5 },      { RADIANT_BLE_DEC_TMD_HEART_RATE, 1 },
		{ RADIANT_BLE_DEC_TMD_MET, 1 },         { RADIANT_BLE_DEC_TMD_ELAPSED, 2 },
		{ RADIANT_BLE_DEC_TMD_REMAINING, 2 },   { RADIANT_BLE_DEC_TMD_FORCE_POWER, 4 },
	};
	struct radiant_ble_dec_ftms_treadmill m;

	for (size_t i = 0; i < ARRAY_SIZE(fields); i++) {
		uint16_t f = fields[i].bit | RADIANT_BLE_DEC_TMD_MORE_DATA;
		uint8_t v[16] = { (uint8_t)f, (uint8_t)(f >> 8) };
		size_t len = 2u + fields[i].size;

		for (size_t k = 2; k < len; k++) {
			v[k] = (uint8_t)(0x13u * k);
		}
		zassert_equal(radiant_ble_decode_ftms_treadmill(v, len, &m), (int)len,
			      "bit %#x", fields[i].bit);
		zassert_false(m.has_speed);
		zassert_true(m.more_data);
		zassert_equal(tmd_present(&m), fields[i].bit, "bit %#x", fields[i].bit);
		check_truncation_narrow(dec_tmd, v, len, sizeof(m),
					(fields[i].bit == RADIANT_BLE_DEC_TMD_PACE ||
					 fields[i].bit == RADIANT_BLE_DEC_TMD_AVG_PACE)
						? len - 1u
						: SIZE_MAX);
	}
}

ZTEST(radiant_ble_decode_ftms, test_treadmill_app_layout)
{
	/* apps/treadmill's record with the HR receiver: speed, distance,
	 * inclination + ramp (0x7FFF), elevation pair, HR, elapsed (flags
	 * 0x051C, 18 bytes). 12.00 km/h, 2345 m, +2.0 %, 1.0 m / 0.5 m,
	 * 155 bpm, 754 s. Without HR: flags 0x041C, 17 bytes. */
	const uint8_t hr[] = { 0x1C, 0x05, 0xB0, 0x04, 0x29, 0x09, 0x00, 0x14, 0x00,
			       0xFF, 0x7F, 0x0A, 0x00, 0x05, 0x00, 0x9B, 0xF2, 0x02 };
	const uint8_t no_hr[] = { 0x1C, 0x04, 0xB0, 0x04, 0x29, 0x09, 0x00, 0x14, 0x00,
				  0xFF, 0x7F, 0x0A, 0x00, 0x05, 0x00, 0xF2, 0x02 };
	struct radiant_ble_dec_ftms_treadmill m;

	zassert_equal(radiant_ble_decode_ftms_treadmill(hr, sizeof(hr), &m), 18);
	zassert_equal(m.speed_centi_kph, 1200);
	zassert_equal(m.distance_m, 2345);
	zassert_equal(m.inclination_tenth_pct, 20);
	zassert_equal(m.ramp_angle_tenth_deg, 0x7FFF);
	zassert_equal(m.pos_elevation_dm, 10);
	zassert_equal(m.neg_elevation_dm, 5);
	zassert_true(m.has_heart_rate);
	zassert_equal(m.heart_rate_bpm, 155);
	zassert_equal(m.elapsed_s, 754);
	check_truncation(dec_tmd, hr, sizeof(hr), sizeof(m));

	zassert_equal(radiant_ble_decode_ftms_treadmill(no_hr, sizeof(no_hr), &m), 17);
	zassert_false(m.has_heart_rate);
	zassert_equal(m.elapsed_s, 754);
}

ZTEST(radiant_ble_decode_ftms, test_treadmill_rfu_and_trailing_ignored)
{
	const uint8_t v[] = { 0x00, 0xE0, 0x10, 0x00, 0x42 };
	struct radiant_ble_dec_ftms_treadmill m;

	zassert_equal(radiant_ble_decode_ftms_treadmill(v, sizeof(v), &m), 4);
	zassert_equal(m.flags, 0xE000);
	zassert_true(m.has_speed);
	zassert_equal(m.speed_centi_kph, 16);
	zassert_equal(tmd_present(&m), 0);
}

ZTEST(radiant_ble_decode_ftms, test_null_and_empty)
{
	struct radiant_ble_dec_ftms_bike b;
	struct radiant_ble_dec_ftms_treadmill t;

	zassert_equal(radiant_ble_decode_ftms_bike(NULL, 2, &b), -EINVAL);
	zassert_equal(radiant_ble_decode_ftms_bike(ibd_all, 2, NULL), -EINVAL);
	zassert_equal(radiant_ble_decode_ftms_treadmill(NULL, 2, &t), -EINVAL);
	zassert_equal(radiant_ble_decode_ftms_treadmill(tmd_all, 2, NULL), -EINVAL);
	/* Flags only with bit 0 clear: the speed is missing. */
	zassert_equal(radiant_ble_decode_ftms_bike(ibd_all, 2, &b), -EMSGSIZE);
	zassert_equal(radiant_ble_decode_ftms_treadmill(tmd_all, 2, &t), -EMSGSIZE);
	zassert_equal(radiant_ble_decode_ftms_bike(ibd_all, 1, &b), -EMSGSIZE);
	zassert_equal(radiant_ble_decode_ftms_treadmill(tmd_all, 0, &t), -EMSGSIZE);
}

/* ── ROUND TRIP ─────────────────────────────────────────────────────────── */
/* The module FTMS data encoders (wip/ble-5: Indoor Bike Data and Treadmill
 * Data, moving from apps/smart_trainer and apps/treadmill) -> the decoders
 * above: cases go here when they merge. */

ZTEST(radiant_ble_decode_ftms, test_bike_gss_uint8_resistance)
{
	/* GSS 2025's layout: Resistance Level uint8 x10 (level 5 -> 50),
	 * then Instantaneous Power. Flags 0x0060, 5 bytes, More Data clear:
	 * speed, resistance, power. 30.00 km/h, 200 W. */
	const uint8_t v[] = { 0x60, 0x00, 0xB8, 0x0B, 0x05, 0xC8, 0x00 };
	struct radiant_ble_dec_ftms_bike m;

	zassert_equal(radiant_ble_decode_ftms_bike(v, sizeof(v), &m), (int)sizeof(v));
	zassert_equal(m.speed_centi_kph, 3000);
	zassert_true(m.has_resistance);
	zassert_true(m.resistance_narrow);
	zassert_equal(m.resistance, 50);
	zassert_true(m.has_power);
	zassert_equal(m.power_w, 200);

	/* Two bytes short of the sint16 layout is neither: refused. */
	zassert_equal(radiant_ble_decode_ftms_bike(v, sizeof(v) - 1u, &m), -EMSGSIZE);
	zassert_false(m.has_resistance || m.has_speed);

	/* The sint16 layout still wins when it fits, and is not marked. */
	const uint8_t w[] = { 0x60, 0x00, 0xB8, 0x0B, 0x05, 0x00, 0xC8, 0x00 };
	zassert_equal(radiant_ble_decode_ftms_bike(w, sizeof(w), &m), (int)sizeof(w));
	zassert_false(m.resistance_narrow);
	zassert_equal(m.resistance, 5);
	zassert_equal(m.power_w, 200);
}

ZTEST(radiant_ble_decode_ftms, test_treadmill_ftms10_uint8_pace)
{
	/* FTMS 1.0's layout: Instantaneous Pace uint8 in 0.1 km/min, then
	 * Elapsed Time. Flags 0x0420: speed, pace, elapsed. 12.00 km/h =
	 * 0.2 km/min -> pace byte 2 -> 150 s / 500 m; elapsed 754 s. */
	const uint8_t v[] = { 0x20, 0x04, 0xB0, 0x04, 0x02, 0xF2, 0x02 };
	struct radiant_ble_dec_ftms_treadmill m;

	zassert_equal(radiant_ble_decode_ftms_treadmill(v, sizeof(v), &m), (int)sizeof(v));
	zassert_equal(m.speed_centi_kph, 1200);
	zassert_true(m.has_pace);
	zassert_true(m.pace_narrow);
	zassert_equal(m.pace_s_per_500m, 150);
	zassert_true(m.has_elapsed);
	zassert_equal(m.elapsed_s, 754);

	/* Both paces narrow: two bytes short of the uint16 layout. A stopped
	 * belt (0) stays 0. */
	const uint8_t both[] = { 0x60, 0x00, 0x00, 0x00, 0x00, 0x03 };
	zassert_equal(radiant_ble_decode_ftms_treadmill(both, sizeof(both), &m),
		      (int)sizeof(both));
	zassert_true(m.pace_narrow);
	zassert_equal(m.pace_s_per_500m, 0);
	zassert_equal(m.avg_pace_s_per_500m, 100);

	/* One byte short with both paces flagged is neither layout. */
	zassert_equal(radiant_ble_decode_ftms_treadmill(both, sizeof(both) - 1u, &m), -EMSGSIZE);
	zassert_false(m.has_pace || m.has_speed);
}
