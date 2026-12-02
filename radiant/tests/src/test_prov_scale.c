/* SPDX-License-Identifier: Apache-2.0 */
#if defined(CONFIG_RADIANT_SEC_PROVENANCE) && !defined(CONFIG_BOARD_NRF54L15DK)
#include <zephyr/ztest.h>

#include <radiant/radiant_profile_provenance_scale.h>

static struct radiant_profile_prov_scale scale;

static void scale_before(void *fixture)
{
	struct radiant_profile_prov_scale_cfg cfg = {
		.channel_id = { 0x34u, 0x12u, 0x77u, 5u },
		.resolution = 10u,
		.empty_threshold = 50u,
		.calibration_age = RADIANT_PROFILE_PROV_CAL_AGE_NONE,
		.simulated = true,
	};
	ARG_UNUSED(fixture);
	zassert_ok(radiant_profile_prov_scale_init(&scale, &cfg));
}

ZTEST_SUITE(prov_scale, NULL, NULL, scale_before, NULL, NULL);

ZTEST(prov_scale, test_manifest_weight_time_settings_and_no_body_composition)
{
	uint8_t man[RADIANT_SEC_PROV_MANIFEST_BYTES];

	zassert_ok(radiant_profile_prov_scale_reading(&scale, 0x12345678u, 7523u,
							  7u, true, true, false));
	radiant_profile_prov_scale_request(&scale, 0x12345000u);
	zassert_ok(radiant_profile_prov_scale_manifest(&scale, 0x123456F8u, man));
	zassert_equal(man[0], RADIANT_PROFILE_PROV_CLASS_SCALE);
	zassert_equal(man[1], RADIANT_PROFILE_PROV_VOUCH_SIMULATED);
	zassert_equal(man[2], RADIANT_PROFILE_PROV_SOURCE_SCALE_SIMULATED);
	zassert_mem_equal(&man[19], ((uint8_t[]){0x78,0x56,0x34,0x12}), 4u);
	zassert_mem_equal(&man[23], ((uint8_t[]){0x63,0x1D,0x00,0x00}), 4u);
	zassert_mem_equal(&man[31], ((uint8_t[]){0x00,0x50,0x34,0x12}), 4u);
	zassert_mem_equal(&man[43], ((uint8_t[]){0x80,0x00}), 2u);
	zassert_equal(man[45], RADIANT_PROFILE_PROV_SCALE_F_UNLOADED_BETWEEN |
					 RADIANT_PROFILE_PROV_SCALE_F_ZEROED_UNLOADED);
	zassert_equal(man[50], 50u);
	zassert_mem_equal(&man[51], ((uint8_t[]){0,0,0}), 3u);
}

ZTEST(prov_scale, test_loaded_tare_sets_negative_vouch_and_epoch_bumps)
{
	uint8_t man[RADIANT_SEC_PROV_MANIFEST_BYTES];

	zassert_ok(radiant_profile_prov_scale_zero(&scale, 128u, false));
	zassert_ok(radiant_profile_prov_scale_settings(&scale, 5u, 40u));
	zassert_ok(radiant_profile_prov_scale_calibrate(&scale, RADIANT_PROFILE_PROV_CAL_MANUAL, 128u));
	zassert_ok(radiant_profile_prov_scale_reading(&scale, 256u, 6500u,
							  1u, false, true, true));
	zassert_ok(radiant_profile_prov_scale_manifest(&scale, 384u, man));
	zassert_equal(man[1], RADIANT_PROFILE_PROV_VOUCH_SIMULATED |
					 RADIANT_PROFILE_PROV_VOUCH_LOADED_TARE);
	zassert_equal(man[45], RADIANT_PROFILE_PROV_SCALE_F_LOADED_TARE |
					 RADIANT_PROFILE_PROV_SCALE_F_ZEROED_UNLOADED);
	zassert_mem_equal(&man[47], ((uint8_t[]){2,0}), 2u);
	zassert_equal(man[50], 40u);
	/* Only the calibration bumps the epoch; the zero and the settings
	 * change do not (12.1.5, "incremented for each calibration"). */
	zassert_mem_equal(&man[51], ((uint8_t[]){1,0,0}), 3u);
	/* Offset 39 names the unloaded zero; the loaded tare does not move it. */
	zassert_mem_equal(&man[39], ((uint8_t[]){0,0,0,0}), 4u);
}

ZTEST(prov_scale, test_unloaded_zero_records_time_without_epoch)
{
	uint8_t man[RADIANT_SEC_PROV_MANIFEST_BYTES];

	zassert_ok(radiant_profile_prov_scale_zero(&scale, 0x200u, true));
	zassert_ok(radiant_profile_prov_scale_zero(&scale, 0x300u, false));
	zassert_ok(radiant_profile_prov_scale_reading(&scale, 0x400u, 7000u,
						      1u, true, true, true));
	zassert_ok(radiant_profile_prov_scale_manifest(&scale, 0x480u, man));
	zassert_mem_equal(&man[39], ((uint8_t[]){0x00,0x02,0,0}), 4u);
	zassert_mem_equal(&man[51], ((uint8_t[]){0,0,0}), 3u);
}
ZTEST(prov_scale, test_invalid_channel_and_weight_sentinels)
{
	struct radiant_profile_prov_scale_cfg cfg = { .resolution = 1u, .empty_threshold = 1u };
	uint8_t man[RADIANT_SEC_PROV_MANIFEST_BYTES];

	zassert_equal(radiant_profile_prov_scale_init(&scale, &cfg), -EINVAL);
	zassert_ok(radiant_profile_prov_scale_init(&scale, &(struct radiant_profile_prov_scale_cfg){
		.channel_id = { 1u, 0u, 0x77u, 5u }, .resolution = 1u, .empty_threshold = 1u,
		.calibration_age = RADIANT_PROFILE_PROV_CAL_AGE_NONE,
	}));
	zassert_equal(radiant_profile_prov_scale_reading(&scale, 1u,
		RADIANT_PROFILE_PROV_SCALE_WEIGHT_COMPUTING, 1u, false, false, false), -EINVAL);
	zassert_ok(radiant_profile_prov_scale_reading(&scale, 1u,
		RADIANT_PROFILE_PROV_SCALE_WEIGHT_FAILED, 1u, false, false, false));
	zassert_ok(radiant_profile_prov_scale_manifest(&scale, 129u, man));
	zassert_equal(man[RADIANT_PROFILE_PROV_MAN_VOUCH], RADIANT_PROFILE_PROV_VOUCH_FAULT);
}

ZTEST(prov_scale, test_held_reading_after_step_off_freezes_stable_duration)
{
	uint8_t man[RADIANT_SEC_PROV_MANIFEST_BYTES];

	zassert_ok(radiant_profile_prov_scale_reading(&scale, 1000u, 7500u,
						      1u, true, true, false));
	radiant_profile_prov_scale_unloaded(&scale, 1300u);
	radiant_profile_prov_scale_unloaded(&scale, 1400u); /* first one stands */
	zassert_ok(radiant_profile_prov_scale_manifest(&scale, 2000u, man));
	zassert_mem_equal(&man[43], ((uint8_t[]){0x2C,0x01}), 2u); /* 300 */
	zassert_mem_equal(&man[23], ((uint8_t[]){0x4C,0x1D,0,0}), 4u);
	/* A new reading runs its own duration again. */
	zassert_ok(radiant_profile_prov_scale_reading(&scale, 3000u, 7400u,
						      2u, true, true, false));
	zassert_ok(radiant_profile_prov_scale_manifest(&scale, 3200u, man));
	zassert_mem_equal(&man[43], ((uint8_t[]){0xC8,0x00}), 2u); /* 200 */
}
#endif
