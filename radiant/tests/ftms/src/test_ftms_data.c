/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The FTMS data record encoders (radiant_ble_ftms_data.c): Treadmill Data
 * (0x2ACD) and Indoor Bike Data (0x2AD2). Byte vectors written out by hand
 * from the record layouts, including the exact records apps/treadmill and
 * apps/smart_trainer put on the air (their own tests drive the same bytes
 * through their state), every field at once, and the error paths.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_ftms_data.h>

/* ── Treadmill Data ─────────────────────────────────────────────────────── */

/* apps/treadmill's record: speed, distance, inclination + ramp angle,
 * elevation pair, elapsed time; heart rate optional. */
ZTEST(ftms_data, test_treadmill_reference_record)
{
	struct radiant_ble_ftms_treadmill_data d = {
		.flags = RADIANT_BLE_FTMS_TD_TOTAL_DISTANCE | RADIANT_BLE_FTMS_TD_INCLINATION |
			 RADIANT_BLE_FTMS_TD_ELEVATION_GAIN | RADIANT_BLE_FTMS_TD_ELAPSED_TIME,
		.speed = 1080u,             /* 10.80 km/h */
		.total_distance_m = 180u,
		.inclination = 20,          /* 2.0 % */
		.ramp_angle = RADIANT_BLE_FTMS_SINT16_UNKNOWN,
		.pos_elevation = 36u,
		.neg_elevation = 0u,
		.elapsed_s = 60u,
	};
	static const uint8_t want[] = {
		0x1C, 0x04,       /* flags: bits 2,3,4,10; bit 0 clear */
		0x38, 0x04,       /* speed 1080 */
		0xB4, 0x00, 0x00, /* 180 m */
		0x14, 0x00,       /* inclination 20 */
		0xFF, 0x7F,       /* ramp angle unknown */
		0x24, 0x00,       /* +elevation 3.6 m */
		0x00, 0x00,       /* -elevation */
		0x3C, 0x00,       /* 60 s */
	};
	static const uint8_t want_hr[] = {
		0x1C, 0x05, 0x38, 0x04, 0xB4, 0x00, 0x00, 0x14, 0x00, 0xFF, 0x7F,
		0x24, 0x00, 0x00, 0x00, 150u, 0x3C, 0x00,
	};
	uint8_t b[RADIANT_BLE_FTMS_TD_MAX];

	zassert_equal(radiant_ble_ftms_treadmill_data_encode(&d, b, sizeof(b)), 17);
	zassert_mem_equal(b, want, sizeof(want));

	d.flags |= RADIANT_BLE_FTMS_TD_HEART_RATE;
	d.heart_rate_bpm = 150u;
	zassert_equal(radiant_ble_ftms_treadmill_data_encode(&d, b, sizeof(b)), 18);
	zassert_mem_equal(b, want_hr, sizeof(want_hr));
	zassert_equal(radiant_ble_ftms_treadmill_data_encode(&d, b, 17u), -ENOMEM);
}

ZTEST(ftms_data, test_treadmill_every_field_in_order)
{
	struct radiant_ble_ftms_treadmill_data d = {
		.flags = 0x1FFEu,           /* every field, bit 0 clear */
		.speed = 0x0201u,
		.avg_speed = 0x0403u,
		.total_distance_m = 0xAA070605u, /* only the low 24 bits go */
		.inclination = -10,
		.ramp_angle = -20,
		.pos_elevation = 0x0908u,
		.neg_elevation = 0x0B0Au,
		.inst_pace_s = 0x2C0Cu,
		.avg_pace_s = 0x2D0Du,
		.total_energy_kcal = 0x0F0Eu,
		.energy_per_hour_kcal = 0x1110u,
		.energy_per_minute_kcal = 0x12u,
		.heart_rate_bpm = 0x13u,
		.met = 0x14u,
		.elapsed_s = 0x1615u,
		.remaining_s = 0x1817u,
		.force_on_belt_n = -2,
		.power_w = 0x1A19,
	};
	static const uint8_t want[RADIANT_BLE_FTMS_TD_MAX] = {
		0xFE, 0x1F, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
		0xF6, 0xFF, 0xEC, 0xFF, 0x08, 0x09, 0x0A, 0x0B,
		0x0C, 0x2C, 0x0D, 0x2D,             /* pace: uint16 seconds (GSS) */
		0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
		0xFE, 0xFF, 0x19, 0x1A,
	};
	uint8_t b[RADIANT_BLE_FTMS_TD_MAX + 4u];

	zassert_equal(radiant_ble_ftms_treadmill_data_len(d.flags), (int)RADIANT_BLE_FTMS_TD_MAX);
	zassert_equal(radiant_ble_ftms_treadmill_data_encode(&d, b, sizeof(b)),
		      (int)RADIANT_BLE_FTMS_TD_MAX);
	zassert_mem_equal(b, want, sizeof(want));
}

/* More Data SET: no Instantaneous Speed field. */
ZTEST(ftms_data, test_treadmill_more_data_omits_speed)
{
	struct radiant_ble_ftms_treadmill_data d = {
		.flags = RADIANT_BLE_FTMS_TD_MORE_DATA | RADIANT_BLE_FTMS_TD_ELAPSED_TIME,
		.speed = 0xFFFFu,
		.elapsed_s = 7u,
	};
	uint8_t b[8];

	zassert_equal(radiant_ble_ftms_treadmill_data_encode(&d, b, sizeof(b)), 4);
	zassert_equal(b[0], 0x01);
	zassert_equal(b[1], 0x04);
	zassert_equal(b[2], 7u);
	zassert_equal(b[3], 0u);

	d.flags = RADIANT_BLE_FTMS_TD_MORE_DATA;
	zassert_equal(radiant_ble_ftms_treadmill_data_len(d.flags), 2);
	d.flags = 0u;
	zassert_equal(radiant_ble_ftms_treadmill_data_len(d.flags), 4, "flags + speed");
}

ZTEST(ftms_data, test_treadmill_errors)
{
	struct radiant_ble_ftms_treadmill_data d = { 0 };
	uint8_t b[RADIANT_BLE_FTMS_TD_MAX];

	zassert_equal(radiant_ble_ftms_treadmill_data_encode(NULL, b, sizeof(b)), -EINVAL);
	zassert_equal(radiant_ble_ftms_treadmill_data_encode(&d, NULL, sizeof(b)), -EINVAL);
	for (unsigned int bit = 13u; bit < 16u; bit++) {
		d.flags = (uint16_t)(1u << bit);
		zassert_equal(radiant_ble_ftms_treadmill_data_len(d.flags), -EINVAL);
		zassert_equal(radiant_ble_ftms_treadmill_data_encode(&d, b, sizeof(b)), -EINVAL);
	}
	d.flags = 0u;
	zassert_equal(radiant_ble_ftms_treadmill_data_encode(&d, b, 3u), -ENOMEM);
	zassert_equal(radiant_ble_ftms_treadmill_data_encode(&d, b, 4u), 4);
}

/* ── Indoor Bike Data ───────────────────────────────────────────────────── */

/* apps/smart_trainer's record: speed, cadence, distance, resistance, power,
 * elapsed time = flags 0x0874, 15 bytes. */
ZTEST(ftms_data, test_indoor_bike_reference_record)
{
	struct radiant_ble_ftms_indoor_bike_data d = {
		.flags = RADIANT_BLE_FTMS_IBD_INST_CADENCE | RADIANT_BLE_FTMS_IBD_TOTAL_DISTANCE |
			 RADIANT_BLE_FTMS_IBD_RESISTANCE | RADIANT_BLE_FTMS_IBD_INST_POWER |
			 RADIANT_BLE_FTMS_IBD_ELAPSED_TIME,
		.speed = 3600u,
		.cadence = 184u,
		.total_distance_m = 200u,
		.resistance = 10,
		.power_w = 250,
		.elapsed_s = 20u,
	};
	static const uint8_t want[] = {
		0x74, 0x08, 0x10, 0x0E, 0xB8, 0x00, 0xC8, 0x00, 0x00,
		0x0A, 0x00, 0xFA, 0x00, 0x14, 0x00,
	};
	uint8_t b[RADIANT_BLE_FTMS_IBD_MAX];

	zassert_equal(d.flags, 0x0874u);
	zassert_equal(radiant_ble_ftms_indoor_bike_data_encode(&d, b, sizeof(b)), 15);
	zassert_mem_equal(b, want, sizeof(want));
	zassert_equal(radiant_ble_ftms_indoor_bike_data_encode(&d, b, 14u), -ENOMEM);

	/* Signed fields go out two's complement. */
	d.power_w = -5;
	d.resistance = -1;
	zassert_equal(radiant_ble_ftms_indoor_bike_data_encode(&d, b, sizeof(b)), 15);
	zassert_equal(b[9], 0xFF);
	zassert_equal(b[10], 0xFF);
	zassert_equal(b[11], 0xFB);
	zassert_equal(b[12], 0xFF);
}

ZTEST(ftms_data, test_indoor_bike_every_field_in_order)
{
	struct radiant_ble_ftms_indoor_bike_data d = {
		.flags = 0x1FFEu,
		.speed = 0x0201u,
		.avg_speed = 0x0403u,
		.cadence = 0x0605u,
		.avg_cadence = 0x0807u,
		.total_distance_m = 0xFF0B0A09u,
		.resistance = 0x0D0C,
		.power_w = 0x0F0E,
		.avg_power_w = 0x1110,
		.total_energy_kcal = 0x1312u,
		.energy_per_hour_kcal = 0x1514u,
		.energy_per_minute_kcal = 0x16u,
		.heart_rate_bpm = 0x17u,
		.met = 0x18u,
		.elapsed_s = 0x1A19u,
		.remaining_s = 0x1C1Bu,
	};
	static const uint8_t want[RADIANT_BLE_FTMS_IBD_MAX] = {
		0xFE, 0x1F, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
		0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12,
		0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C,
	};
	uint8_t b[RADIANT_BLE_FTMS_IBD_MAX];

	zassert_equal(radiant_ble_ftms_indoor_bike_data_len(d.flags),
		      (int)RADIANT_BLE_FTMS_IBD_MAX);
	zassert_equal(radiant_ble_ftms_indoor_bike_data_encode(&d, b, sizeof(b)),
		      (int)RADIANT_BLE_FTMS_IBD_MAX);
	zassert_mem_equal(b, want, sizeof(want));
}

ZTEST(ftms_data, test_indoor_bike_errors)
{
	struct radiant_ble_ftms_indoor_bike_data d = { .flags = RADIANT_BLE_FTMS_IBD_MORE_DATA };
	uint8_t b[RADIANT_BLE_FTMS_IBD_MAX];

	zassert_equal(radiant_ble_ftms_indoor_bike_data_encode(&d, b, sizeof(b)), 2);
	zassert_equal(radiant_ble_ftms_indoor_bike_data_encode(NULL, b, sizeof(b)), -EINVAL);
	zassert_equal(radiant_ble_ftms_indoor_bike_data_encode(&d, NULL, sizeof(b)), -EINVAL);
	d.flags = 0x2000u;
	zassert_equal(radiant_ble_ftms_indoor_bike_data_encode(&d, b, sizeof(b)), -EINVAL);
	d.flags = 0x8000u;
	zassert_equal(radiant_ble_ftms_indoor_bike_data_len(d.flags), -EINVAL);
	d.flags = 0u;
	zassert_equal(radiant_ble_ftms_indoor_bike_data_encode(&d, b, 1u), -ENOMEM);
}

ZTEST_SUITE(ftms_data, NULL, NULL, NULL, NULL, NULL);
