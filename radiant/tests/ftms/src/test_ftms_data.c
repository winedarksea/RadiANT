/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The FTMS data record encoders (radiant_ble_ftms_data.c), one per machine
 * type. Byte vectors written out by hand from the record layouts, including
 * the exact records apps/treadmill and apps/smart_trainer put on the air
 * (their own tests drive the same bytes through their state), every field at
 * once, and the error paths. For the four types no application sends yet, also
 * the split into notifications (FTMS 4.19), for every set of fields.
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

/* ── Cross Trainer Data ─────────────────────────────────────────────────── */

static const struct radiant_ble_ftms_cross_trainer_data ctd_all = {
	.flags = 0xFFFEu,           /* every field, bit 0 clear, backward */
	.speed = 0x0201u,
	.avg_speed = 0x0403u,
	.total_distance_m = 0xAA070605u, /* only the low 24 bits go */
	.step_rate_spm = 0x0908u,
	.avg_step_rate_spm = 0x0B0Au,
	.stride_count = 0x0D0Cu,
	.pos_elevation_m = 0x0F0Eu,
	.neg_elevation_m = 0x1110u,
	.inclination = 0x1312,
	.ramp_angle = 0x1514,
	.resistance = 0x1716,
	.power_w = 0x1918,
	.avg_power_w = 0x1B1A,
	.total_energy_kcal = 0x1D1Cu,
	.energy_per_hour_kcal = 0x1F1Eu,
	.energy_per_minute_kcal = 0x20u,
	.heart_rate_bpm = 0x21u,
	.met = 0x22u,
	.elapsed_s = 0x2423u,
	.remaining_s = 0x2625u,
};

ZTEST(ftms_data, test_cross_trainer_every_field_in_order)
{
	/* THREE bytes of flags. */
	static const uint8_t want[RADIANT_BLE_FTMS_CTD_MAX] = {
		0xFE, 0xFF, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
		0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13,
		0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E,
		0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26,
	};
	uint8_t b[RADIANT_BLE_FTMS_CTD_MAX + 4u];

	zassert_equal(radiant_ble_ftms_cross_trainer_data_encode(&ctd_all, b, sizeof(b)),
		      (int)RADIANT_BLE_FTMS_CTD_MAX);
	zassert_mem_equal(b, want, sizeof(want));
}

ZTEST(ftms_data, test_cross_trainer_direction_and_signed_fields)
{
	/* 9.60 km/h, inclination -2.5 %, resistance level 6 = 60, power -5 W. */
	struct radiant_ble_ftms_cross_trainer_data d = {
		.flags = RADIANT_BLE_FTMS_CTD_INCLINATION | RADIANT_BLE_FTMS_CTD_RESISTANCE |
			 RADIANT_BLE_FTMS_CTD_INST_POWER,
		.speed = 960u,
		.inclination = -25,
		.ramp_angle = RADIANT_BLE_FTMS_SINT16_UNKNOWN,
		.resistance = 60,
		.power_w = -5,
	};
	uint8_t want[] = { 0xC0, 0x01, 0x00, 0xC0, 0x03, 0xE7, 0xFF, 0xFF, 0x7F,
			   0x3C, 0x00, 0xFB, 0xFF };
	uint8_t b[RADIANT_BLE_FTMS_CTD_MAX];

	zassert_equal(radiant_ble_ftms_cross_trainer_data_encode(&d, b, sizeof(b)), 13);
	zassert_mem_equal(b, want, sizeof(want));

	/* Backward sets bit 15 and adds no byte. */
	d.flags |= RADIANT_BLE_FTMS_CTD_BACKWARD;
	want[1] = 0x81;
	zassert_equal(radiant_ble_ftms_cross_trainer_data_encode(&d, b, sizeof(b)), 13);
	zassert_mem_equal(b, want, sizeof(want));
	zassert_equal(radiant_ble_ftms_cross_trainer_data_encode(&d, b, 12u), -ENOMEM);
}

/* ── Step Climber Data ──────────────────────────────────────────────────── */

static const struct radiant_ble_ftms_step_climber_data step_all = {
	.flags = 0x01FEu,
	.floors = 0x0201u,
	.step_count = 0x0403u,
	.step_rate_spm = 0x0605u,
	.avg_step_rate_spm = 0x0807u,
	.pos_elevation_m = 0x0A09u,
	.total_energy_kcal = 0x0C0Bu,
	.energy_per_hour_kcal = 0x0E0Du,
	.energy_per_minute_kcal = 0x0Fu,
	.heart_rate_bpm = 0x10u,
	.met = 0x11u,
	.elapsed_s = 0x1312u,
	.remaining_s = 0x1514u,
};

ZTEST(ftms_data, test_step_climber_every_field_in_order)
{
	static const uint8_t want[RADIANT_BLE_FTMS_STEP_MAX] = {
		0xFE, 0x01, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A,
		0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15,
	};
	uint8_t b[RADIANT_BLE_FTMS_STEP_MAX + 4u];

	zassert_equal(radiant_ble_ftms_step_climber_data_encode(&step_all, b, sizeof(b)),
		      (int)RADIANT_BLE_FTMS_STEP_MAX);
	zassert_mem_equal(b, want, sizeof(want));
}

/* ── Stair Climber Data ─────────────────────────────────────────────────── */

static const struct radiant_ble_ftms_stair_climber_data stair_all = {
	.flags = 0x03FEu,
	.floors = 0x0201u,
	.step_rate_spm = 0x0403u,
	.avg_step_rate_spm = 0x0605u,
	.pos_elevation_m = 0x0807u,
	.stride_count = 0x0A09u,
	.total_energy_kcal = 0x0C0Bu,
	.energy_per_hour_kcal = 0x0E0Du,
	.energy_per_minute_kcal = 0x0Fu,
	.heart_rate_bpm = 0x10u,
	.met = 0x11u,
	.elapsed_s = 0x1312u,
	.remaining_s = 0x1514u,
};

ZTEST(ftms_data, test_stair_climber_every_field_in_order)
{
	static const uint8_t want[RADIANT_BLE_FTMS_STAIR_MAX] = {
		0xFE, 0x03, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A,
		0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15,
	};
	uint8_t b[RADIANT_BLE_FTMS_STAIR_MAX + 4u];

	zassert_equal(radiant_ble_ftms_stair_climber_data_encode(&stair_all, b, sizeof(b)),
		      (int)RADIANT_BLE_FTMS_STAIR_MAX);
	zassert_mem_equal(b, want, sizeof(want));
}

/* ── Rower Data ─────────────────────────────────────────────────────────── */

static const struct radiant_ble_ftms_rower_data rwd_all = {
	.flags = 0x1FFEu,
	.stroke_rate = 0x01u,
	.stroke_count = 0x0302u,
	.avg_stroke_rate = 0x04u,
	.total_distance_m = 0xFF070605u,
	.inst_pace_s = 0x0908u,
	.avg_pace_s = 0x0B0Au,
	.power_w = 0x0D0C,
	.avg_power_w = 0x0F0E,
	.resistance = 0x1110,
	.total_energy_kcal = 0x1312u,
	.energy_per_hour_kcal = 0x1514u,
	.energy_per_minute_kcal = 0x16u,
	.heart_rate_bpm = 0x17u,
	.met = 0x18u,
	.elapsed_s = 0x1A19u,
	.remaining_s = 0x1C1Bu,
};

ZTEST(ftms_data, test_rower_every_field_in_order)
{
	static const uint8_t want[RADIANT_BLE_FTMS_RWD_MAX] = {
		0xFE, 0x1F, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
		0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12,
		0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C,
	};
	uint8_t b[RADIANT_BLE_FTMS_RWD_MAX + 4u];

	zassert_equal(radiant_ble_ftms_rower_data_encode(&rwd_all, b, sizeof(b)),
		      (int)RADIANT_BLE_FTMS_RWD_MAX);
	zassert_mem_equal(b, want, sizeof(want));
}

ZTEST(ftms_data, test_rower_reference_record)
{
	/* 28 strokes a minute, 240 strokes, 2000 m, 2:05 per 500 m, 180 W,
	 * 500 s: flags 0x082C, 14 bytes. */
	const struct radiant_ble_ftms_rower_data d = {
		.flags = RADIANT_BLE_FTMS_RWD_TOTAL_DISTANCE | RADIANT_BLE_FTMS_RWD_INST_PACE |
			 RADIANT_BLE_FTMS_RWD_INST_POWER | RADIANT_BLE_FTMS_RWD_ELAPSED_TIME,
		.stroke_rate = 56u,         /* half strokes */
		.stroke_count = 240u,
		.total_distance_m = 2000u,
		.inst_pace_s = 125u,
		.power_w = 180,
		.elapsed_s = 500u,
	};
	static const uint8_t want[] = { 0x2C, 0x08, 0x38, 0xF0, 0x00, 0xD0, 0x07, 0x00,
					0x7D, 0x00, 0xB4, 0x00, 0xF4, 0x01 };
	uint8_t b[RADIANT_BLE_FTMS_RWD_MAX];

	zassert_equal(radiant_ble_ftms_rower_data_encode(&d, b, sizeof(b)), 14);
	zassert_mem_equal(b, want, sizeof(want));
}

/* ── The four together: errors and splitting ────────────────────────────── */

static int ctd_enc(uint32_t f, uint8_t *b, size_t cap)
{
	struct radiant_ble_ftms_cross_trainer_data d = ctd_all;

	d.flags = f;
	return radiant_ble_ftms_cross_trainer_data_encode(&d, b, cap);
}
static int ctd_part(uint32_t f, unsigned int part, uint8_t *b, size_t cap)
{
	struct radiant_ble_ftms_cross_trainer_data d = ctd_all;

	d.flags = f;
	return radiant_ble_ftms_cross_trainer_data_part(&d, part, b, cap);
}
static int ctd_len(uint32_t f)
{
	return radiant_ble_ftms_cross_trainer_data_len(f);
}
static int step_enc(uint32_t f, uint8_t *b, size_t cap)
{
	struct radiant_ble_ftms_step_climber_data d = step_all;

	d.flags = (uint16_t)f;
	return radiant_ble_ftms_step_climber_data_encode(&d, b, cap);
}
static int step_part(uint32_t f, unsigned int part, uint8_t *b, size_t cap)
{
	struct radiant_ble_ftms_step_climber_data d = step_all;

	d.flags = (uint16_t)f;
	return radiant_ble_ftms_step_climber_data_part(&d, part, b, cap);
}
static int step_len(uint32_t f)
{
	return radiant_ble_ftms_step_climber_data_len((uint16_t)f);
}
static int stair_enc(uint32_t f, uint8_t *b, size_t cap)
{
	struct radiant_ble_ftms_stair_climber_data d = stair_all;

	d.flags = (uint16_t)f;
	return radiant_ble_ftms_stair_climber_data_encode(&d, b, cap);
}
static int stair_part(uint32_t f, unsigned int part, uint8_t *b, size_t cap)
{
	struct radiant_ble_ftms_stair_climber_data d = stair_all;

	d.flags = (uint16_t)f;
	return radiant_ble_ftms_stair_climber_data_part(&d, part, b, cap);
}
static int stair_len(uint32_t f)
{
	return radiant_ble_ftms_stair_climber_data_len((uint16_t)f);
}
static int rwd_enc(uint32_t f, uint8_t *b, size_t cap)
{
	struct radiant_ble_ftms_rower_data d = rwd_all;

	d.flags = (uint16_t)f;
	return radiant_ble_ftms_rower_data_encode(&d, b, cap);
}
static int rwd_part(uint32_t f, unsigned int part, uint8_t *b, size_t cap)
{
	struct radiant_ble_ftms_rower_data d = rwd_all;

	d.flags = (uint16_t)f;
	return radiant_ble_ftms_rower_data_part(&d, part, b, cap);
}
static int rwd_len(uint32_t f)
{
	return radiant_ble_ftms_rower_data_len((uint16_t)f);
}

/* What the specification says of each record, written out again here: the size
 * of Flags and of what each bit announces, and the parts a full record needs
 * at the default ATT_MTU. */
static const struct machine {
	const char *name;
	int (*enc)(uint32_t f, uint8_t *b, size_t cap);
	int (*part)(uint32_t f, unsigned int part, uint8_t *b, size_t cap);
	int (*len)(uint32_t f);
	unsigned int head;
	unsigned int bits;
	uint8_t size[15];
	unsigned int full_len;
	unsigned int full_parts;
	unsigned int first_reserved;
	unsigned int flag_bits;
} machines[] = {
	{ "cross trainer", ctd_enc, ctd_part, ctd_len, 3u, 15u,
	  { 2, 2, 3, 4, 2, 4, 4, 2, 2, 2, 5, 1, 1, 2, 2 }, 41u, 3u, 16u, 32u },
	{ "step climber", step_enc, step_part, step_len, 2u, 9u,
	  { 4, 2, 2, 2, 5, 1, 1, 2, 2 }, 23u, 2u, 9u, 16u },
	{ "stair climber", stair_enc, stair_part, stair_len, 2u, 10u,
	  { 2, 2, 2, 2, 2, 5, 1, 1, 2, 2 }, 23u, 2u, 10u, 16u },
	{ "rower", rwd_enc, rwd_part, rwd_len, 2u, 13u,
	  { 3, 1, 3, 2, 2, 2, 2, 2, 5, 1, 1, 2, 2 }, 30u, 2u, 13u, 16u },
};

ZTEST(ftms_data, test_new_machines_more_data_and_errors)
{
	uint8_t b[64];

	for (size_t i = 0; i < ARRAY_SIZE(machines); i++) {
		const struct machine *m = &machines[i];

		/* More Data SET: the flags alone. CLEAR: the gated fields. */
		zassert_equal(m->enc(1u, b, sizeof(b)), (int)m->head, "%s", m->name);
		zassert_equal(b[0], 1u);
		zassert_equal(b[1], 0u);
		zassert_equal(m->enc(0u, b, sizeof(b)), (int)(m->head + m->size[0]), "%s",
			      m->name);
		zassert_equal(m->enc(0u, b, m->head + m->size[0] - 1u), -ENOMEM, "%s", m->name);
		for (unsigned int bit = m->first_reserved; bit < m->flag_bits; bit++) {
			zassert_equal(m->len(1u << bit), -EINVAL, "%s bit %u", m->name, bit);
			zassert_equal(m->enc(1u << bit, b, sizeof(b)), -EINVAL);
			zassert_equal(m->part(1u << bit, 0u, b, sizeof(b)), -EINVAL);
		}
		zassert_equal(m->part(0u, 0u, b, RADIANT_BLE_FTMS_PART_MIN_CAP - 1u), -ENOMEM);
	}
	zassert_equal(radiant_ble_ftms_cross_trainer_data_encode(NULL, b, sizeof(b)), -EINVAL);
	zassert_equal(radiant_ble_ftms_cross_trainer_data_encode(&ctd_all, NULL, 64u), -EINVAL);
	zassert_equal(radiant_ble_ftms_cross_trainer_data_part(NULL, 0u, b, sizeof(b)), -EINVAL);
	zassert_equal(radiant_ble_ftms_cross_trainer_data_part(&ctd_all, 0u, NULL, 64u), -EINVAL);
	zassert_equal(radiant_ble_ftms_step_climber_data_encode(NULL, b, sizeof(b)), -EINVAL);
	zassert_equal(radiant_ble_ftms_step_climber_data_encode(&step_all, NULL, 64u), -EINVAL);
	zassert_equal(radiant_ble_ftms_step_climber_data_part(NULL, 0u, b, sizeof(b)), -EINVAL);
	zassert_equal(radiant_ble_ftms_step_climber_data_part(&step_all, 0u, NULL, 64u), -EINVAL);
	zassert_equal(radiant_ble_ftms_stair_climber_data_encode(NULL, b, sizeof(b)), -EINVAL);
	zassert_equal(radiant_ble_ftms_stair_climber_data_encode(&stair_all, NULL, 64u), -EINVAL);
	zassert_equal(radiant_ble_ftms_stair_climber_data_part(NULL, 0u, b, sizeof(b)), -EINVAL);
	zassert_equal(radiant_ble_ftms_stair_climber_data_part(&stair_all, 0u, NULL, 64u), -EINVAL);
	zassert_equal(radiant_ble_ftms_rower_data_encode(NULL, b, sizeof(b)), -EINVAL);
	zassert_equal(radiant_ble_ftms_rower_data_encode(&rwd_all, NULL, 64u), -EINVAL);
	zassert_equal(radiant_ble_ftms_rower_data_part(NULL, 0u, b, sizeof(b)), -EINVAL);
	zassert_equal(radiant_ble_ftms_rower_data_part(&rwd_all, 0u, NULL, 64u), -EINVAL);
}

static uint32_t flags_of(const struct machine *m, const uint8_t *b)
{
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
	       ((m->head == 3u) ? ((uint32_t)b[2] << 16) : 0u);
}

/* The record `flags` split at `cap`: More Data on all parts but the last, each
 * field once, with the bytes it has in the whole record. Returns the parts. */
static unsigned int check_split(const struct machine *m, uint32_t flags, size_t cap)
{
	uint8_t whole[64];
	uint8_t b[64];
	const uint8_t *at[15] = { 0 };
	uint32_t seen = 0u;
	size_t off = m->head;
	unsigned int part = 0u;
	int total = m->enc(flags, whole, sizeof(whole));
	int len;

	for (unsigned int bit = 0u; bit < m->bits; bit++) {
		if ((bit == 0u) || (flags & (1u << bit)) != 0u) {
			at[bit] = &whole[off];
			off += m->size[bit];
		}
	}
	zassert_equal(total, (int)off, "%s %#x", m->name, flags);

	for (; (len = m->part(flags, part, b, cap)) != 0; part++) {
		uint32_t f = flags_of(m, b);
		uint8_t next[64];
		bool last = m->part(flags, part + 1u, next, cap) == 0;

		zassert_true(len > 0 && (size_t)len <= cap, "%s %#x part %u: %d", m->name, flags,
			     part, len);
		zassert_equal((f & 1u) == 0u, last, "%s %#x part %u: More Data", m->name, flags,
			      part);
		if (m->head == 3u) {
			zassert_equal(f & RADIANT_BLE_FTMS_CTD_BACKWARD,
				      flags & RADIANT_BLE_FTMS_CTD_BACKWARD, "direction");
		}
		off = m->head;
		for (unsigned int bit = 0u; bit < m->bits; bit++) {
			bool present = ((f >> bit) & 1u) != ((bit == 0u) ? 1u : 0u);

			if (!present) {
				continue;
			}
			zassert_equal(seen & (1u << bit), 0u, "%s bit %u twice", m->name, bit);
			seen |= 1u << bit;
			zassert_not_null(at[bit], "%s bit %u not in the record", m->name, bit);
			zassert_mem_equal(&b[off], at[bit], m->size[bit], "%s bit %u", m->name,
					  bit);
			off += m->size[bit];
		}
		zassert_equal(off, (size_t)len, "%s %#x part %u", m->name, flags, part);
	}
	zassert_equal(seen, (flags & ((1u << m->bits) - 1u)) | 1u, "%s %#x: every field once",
		      m->name, flags);
	zassert_equal(m->part(flags, part + 1u, b, cap), 0, "nothing after the last part");
	return part;
}

ZTEST(ftms_data, test_new_machines_split)
{
	for (size_t i = 0; i < ARRAY_SIZE(machines); i++) {
		const struct machine *m = &machines[i];
		uint32_t full = (1u << m->bits) - 2u;

		zassert_equal(m->len(full), (int)m->full_len, "%s", m->name);
		zassert_equal(check_split(m, full, 20u), m->full_parts, "%s", m->name);
		zassert_equal(check_split(m, full, m->full_len), 1u, "%s", m->name);
		zassert_equal(check_split(m, full, m->full_len - 1u), 2u, "%s", m->name);
		/* The caller's More Data bit is ignored. */
		{
			uint8_t a[64];
			uint8_t b[64];
			int len = m->part(full, 0u, a, 20u);

			zassert_equal(m->part(full | 1u, 0u, b, 20u), len);
			zassert_mem_equal(a, b, (size_t)len);
		}
		/* Every set of fields, at the default MTU and at the smallest cap.
		 * A record that fits is one part. The GATT glue
		 * (radiant_ble_ftms.c) sends at most 4. */
		for (uint32_t f = 0u; f <= full; f += 2u) {
			unsigned int parts = check_split(m, f, 20u);

			zassert_equal(parts == 1u, m->len(f) <= 20, "%s %#x", m->name, f);
			zassert_true(parts <= 4u, "%s %#x: %u parts", m->name, f, parts);
			(void)check_split(m, f, RADIANT_BLE_FTMS_PART_MIN_CAP);
		}
	}
	(void)check_split(&machines[0], 0xFFFEu, 20u); /* backward */
}

ZTEST_SUITE(ftms_data, NULL, NULL, NULL, NULL, NULL);
