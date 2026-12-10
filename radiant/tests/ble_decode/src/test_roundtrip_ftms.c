/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Encode -> decode round trips for the FTMS data records: the module's
 * encoders (radiant_ble_ftms_data.c) against the receiver's decoders
 * (radiant_ble_decode.c), every field at once and each reference machine's
 * record. A width disagreement between the two (Resistance Level, pace)
 * shows up here as a misaligned field.
 */

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_decode.h>
#include <radiant/radiant_ble_ftms_data.h>

ZTEST_SUITE(radiant_ble_roundtrip_ftms, NULL, NULL, NULL, NULL, NULL);

ZTEST(radiant_ble_roundtrip_ftms, test_indoor_bike_every_field)
{
	const struct radiant_ble_ftms_indoor_bike_data d = {
		.flags = 0x1FFEu, .speed = 2500u, .avg_speed = 2200u, .cadence = 180u,
		.avg_cadence = 170u, .total_distance_m = 0x123456u, .resistance = -3,
		.power_w = 250, .avg_power_w = -1, .total_energy_kcal = 0x0102u,
		.energy_per_hour_kcal = 0x0304u, .energy_per_minute_kcal = 5u,
		.heart_rate_bpm = 140u, .met = 45u, .elapsed_s = 3600u, .remaining_s = 60u,
	};
	struct radiant_ble_dec_ftms_bike m;
	uint8_t b[RADIANT_BLE_FTMS_IBD_MAX];
	int len = radiant_ble_ftms_indoor_bike_data_encode(&d, b, sizeof(b));

	zassert_equal(len, (int)RADIANT_BLE_FTMS_IBD_MAX);
	zassert_equal(radiant_ble_decode_ftms_bike(b, (size_t)len, &m), len);
	zassert_equal(m.flags, d.flags);
	zassert_equal(m.speed_centi_kph, d.speed);
	zassert_equal(m.avg_speed_centi_kph, d.avg_speed);
	zassert_equal(m.cadence_half_rpm, d.cadence);
	zassert_equal(m.avg_cadence_half_rpm, d.avg_cadence);
	zassert_equal(m.distance_m, d.total_distance_m);
	zassert_equal(m.resistance, d.resistance);
	zassert_equal(m.power_w, d.power_w);
	zassert_equal(m.avg_power_w, d.avg_power_w);
	zassert_equal(m.energy.total_kcal, d.total_energy_kcal);
	zassert_equal(m.energy.per_hour_kcal, d.energy_per_hour_kcal);
	zassert_equal(m.energy.per_minute_kcal, d.energy_per_minute_kcal);
	zassert_equal(m.heart_rate_bpm, d.heart_rate_bpm);
	zassert_equal(m.met_tenths, d.met);
	zassert_equal(m.elapsed_s, d.elapsed_s);
	zassert_equal(m.remaining_s, d.remaining_s);
}

ZTEST(radiant_ble_roundtrip_ftms, test_treadmill_every_field)
{
	const struct radiant_ble_ftms_treadmill_data d = {
		.flags = 0x1FFEu, .speed = 1080u, .avg_speed = 1000u,
		.total_distance_m = 4321u, .inclination = -15, .ramp_angle = 25,
		.pos_elevation = 36u, .neg_elevation = 12u, .inst_pace_s = 167u,
		.avg_pace_s = 180u, .total_energy_kcal = 300u, .energy_per_hour_kcal = 600u,
		.energy_per_minute_kcal = 10u, .heart_rate_bpm = 150u, .met = 80u,
		.elapsed_s = 1800u, .remaining_s = 600u, .force_on_belt_n = -4, .power_w = 220,
	};
	struct radiant_ble_dec_ftms_treadmill m;
	uint8_t b[RADIANT_BLE_FTMS_TD_MAX];
	int len = radiant_ble_ftms_treadmill_data_encode(&d, b, sizeof(b));

	zassert_equal(len, (int)RADIANT_BLE_FTMS_TD_MAX);
	zassert_equal(radiant_ble_decode_ftms_treadmill(b, (size_t)len, &m), len);
	zassert_equal(m.flags, d.flags);
	zassert_equal(m.speed_centi_kph, d.speed);
	zassert_equal(m.avg_speed_centi_kph, d.avg_speed);
	zassert_equal(m.distance_m, d.total_distance_m);
	zassert_equal(m.inclination_tenth_pct, d.inclination);
	zassert_equal(m.ramp_angle_tenth_deg, d.ramp_angle);
	zassert_equal(m.pos_elevation_dm, d.pos_elevation);
	zassert_equal(m.neg_elevation_dm, d.neg_elevation);
	zassert_equal(m.pace_s_per_500m, d.inst_pace_s);
	zassert_equal(m.avg_pace_s_per_500m, d.avg_pace_s);
	zassert_equal(m.energy.total_kcal, d.total_energy_kcal);
	zassert_equal(m.energy.per_hour_kcal, d.energy_per_hour_kcal);
	zassert_equal(m.energy.per_minute_kcal, d.energy_per_minute_kcal);
	zassert_equal(m.heart_rate_bpm, d.heart_rate_bpm);
	zassert_equal(m.met_tenths, d.met);
	zassert_equal(m.elapsed_s, d.elapsed_s);
	zassert_equal(m.remaining_s, d.remaining_s);
	zassert_equal(m.force_on_belt_n, d.force_on_belt_n);
	zassert_equal(m.power_w, d.power_w);
}
