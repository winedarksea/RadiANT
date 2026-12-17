/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/bike_light/src/light_duty.h.
 *
 * Covers: off is dark at every intensity; HIGH at 100 % is full; the duty
 * never falls as the level or the intensity rises; either brake is full
 * bright whatever the intensity, a maker's override is not; the 0xFD-0xFF
 * sentinels and anything above 100 count as 100 %; a lit level never rounds
 * to dark, intensity 0 included.
 */

#include <zephyr/ztest.h>

#include "light_duty.h"

#define OFF  RADIANT_PROFILE_LIGHT_LEVEL_OFF
#define LOW  RADIANT_PROFILE_LIGHT_LEVEL_LOW
#define MED  RADIANT_PROFILE_LIGHT_LEVEL_MED
#define HIGH RADIANT_PROFILE_LIGHT_LEVEL_HIGH

ZTEST(light_duty, test_off_is_dark)
{
	for (unsigned int i = 0u; i <= 255u; i++) {
		zassert_equal(light_duty(OFF, (uint8_t)i, 0u), 0u, "intensity %u", i);
		zassert_equal(light_duty(OFF, (uint8_t)i, BIT(RADIANT_LIGHT_OVR_BRAKE)), 0u,
			      "brake, intensity %u", i);
	}
}

ZTEST(light_duty, test_full)
{
	zassert_equal(light_duty(HIGH, 100u, 0u), 255u);
	zassert_equal(light_duty(MED, 100u, 0u), 170u);
	zassert_equal(light_duty(LOW, 100u, 0u), 85u);
	zassert_equal(light_duty(HIGH, 50u, 0u), 128u);
}

ZTEST(light_duty, test_monotonic)
{
	for (unsigned int i = 0u; i <= 255u; i++) {
		uint8_t prev = 0u;

		for (uint8_t lv = OFF; lv <= HIGH; lv++) {
			uint8_t d = light_duty(lv, (uint8_t)i, 0u);

			zassert_true(d >= prev, "level %u intensity %u: %u < %u", lv, i, d, prev);
			prev = d;
		}
	}
	for (uint8_t lv = LOW; lv <= HIGH; lv++) {
		uint8_t prev = 0u;

		for (unsigned int i = 0u; i <= 100u; i++) {
			uint8_t d = light_duty(lv, (uint8_t)i, 0u);

			zassert_true(d >= prev, "level %u intensity %u: %u < %u", lv, i, d, prev);
			prev = d;
		}
	}
}

ZTEST(light_duty, test_brake_is_full)
{
	for (uint8_t lv = LOW; lv <= HIGH; lv++) {
		zassert_equal(light_duty(lv, 20u, BIT(RADIANT_LIGHT_OVR_BRAKE)), 255u);
		zassert_equal(light_duty(lv, 20u, BIT(RADIANT_LIGHT_OVR_BRAKE_LOCAL)), 255u);
		zassert_equal(light_duty(lv, 0u, BIT(RADIANT_LIGHT_OVR_BRAKE) |
						     BIT(RADIANT_LIGHT_OVR_MAKER)), 255u);
	}
}

ZTEST(light_duty, test_maker_override_is_not_a_brake)
{
	zassert_equal(light_duty(HIGH, 20u, BIT(RADIANT_LIGHT_OVR_MAKER)),
		      light_duty(HIGH, 20u, 0u));
	zassert_true(light_duty(HIGH, 20u, BIT(RADIANT_LIGHT_OVR_MAKER)) < 255u);
}

ZTEST(light_duty, test_sentinels_count_as_full)
{
	static const uint8_t s[] = {
		RADIANT_PROFILE_LIGHT_INTENSITY_BRAKE, RADIANT_PROFILE_LIGHT_INTENSITY_AUTO,
		RADIANT_PROFILE_LIGHT_INTENSITY_INVALID, 101u,
	};

	for (size_t k = 0u; k < ARRAY_SIZE(s); k++) {
		for (uint8_t lv = LOW; lv <= HIGH; lv++) {
			zassert_equal(light_duty(lv, s[k], 0u), light_duty(lv, 100u, 0u),
				      "intensity 0x%02x level %u", s[k], lv);
		}
	}
}

ZTEST(light_duty, test_lit_never_dark)
{
	zassert_equal(light_duty(LOW, 1u, 0u), 1u);
	zassert_equal(light_duty(LOW, 0u, 0u), 1u);
	zassert_equal(light_duty(HIGH, 0u, 0u), 1u);
	for (uint8_t lv = LOW; lv <= HIGH; lv++) {
		for (unsigned int i = 0u; i <= 255u; i++) {
			zassert_true(light_duty(lv, (uint8_t)i, 0u) >= 1u, "level %u intensity %u",
				     lv, i);
		}
	}
}

ZTEST_SUITE(light_duty, NULL, NULL, NULL, NULL, NULL);
