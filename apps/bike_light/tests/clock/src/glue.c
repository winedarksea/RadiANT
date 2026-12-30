/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/bike_light/src/light_glue.h and
 * radiant_light_master.
 *
 * Covers: a main light and a secondary run the app's own event order
 * (ANT's buffered model: the frame loaded on an EVENT_TX goes out a period
 * later) and the secondary lands in phase with the main, not a period
 * behind; the build-time mode check agrees with radiant_light_master_init().
 */

#include <zephyr/ztest.h>

#include <string.h>

#include "light_glue.h"

#define P LIGHT_CLOCK_PERIOD_US

/* A RearVue 820 network (test_light_master.c): main 25738 tt 0x75. */
static const uint8_t connect_main[8] = {0x21, 0x01, 0x01, 0x04, 0x58, 0x8A, 0x64, 0x76};
static const uint8_t connect_sec[8] = {0x21, 0x02, 0xFF, 0x04, 0x58, 0x8A, 0x64, 0x76};
/* Beam off to every light; the mode byte is set below. */
static const uint8_t settings_all[8] = {0x22, 0x00, 0xF8, 0x84, 0x04, 0x10, 0x01, 0xFF};

static struct radiant_light_master main_lm;
static struct radiant_light_master sec_lm;

static struct radiant_light_master_cfg app_cfg(uint8_t initial_mode)
{
	struct radiant_light_master_cfg c;

	memset(&c, 0, sizeof(c));
	c.light_type = RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT;
	c.std_modes = BIKE_LIGHT_STD_MODES;
	c.beacon_modes = BIKE_LIGHT_BEACON_MODES;
	c.battery_capacity = 0xFFu;
	c.battery = RADIANT_PROFILE_LIGHT_BATTERY_GOOD;
	c.brake_only_mode = BIKE_LIGHT_BRAKE_ONLY;
	c.initial_mode = initial_mode;
	c.device_number = 25738u;
	c.trans_type = 0x75u;
	return c;
}

/* Position in the pattern at `t`, in microseconds. */
static uint64_t pos_us(const struct radiant_light_master *m, const struct light_clock *c,
		       uint32_t t)
{
	return (uint64_t)(uint16_t)(m->tick - m->phase_origin) * P + light_clock_since(c, t);
}

ZTEST(light_glue, test_secondary_in_phase_with_main)
{
	struct radiant_light_master_cfg cfg = app_cfg(0u);
	struct radiant_light_action_args a;
	struct light_clock mclk = {0};
	struct light_clock sclk = {0};
	uint8_t set[8];
	uint8_t body[8];
	struct radiant_light_phase ph;
	bool acked;
	bool aligned = false;
	uint32_t t = 1000u;

	zassert_equal(radiant_light_master_init(&main_lm, &cfg), 0);
	zassert_equal(radiant_light_master_init(&sec_lm, &cfg), 0);
	zassert_equal(radiant_light_master_rx(&main_lm, connect_main), 0);
	zassert_equal(radiant_light_master_rx(&sec_lm, connect_sec), 0);
	(void)radiant_light_master_action(&main_lm, &a);
	(void)radiant_light_master_action(&sec_lm, &a);
	memcpy(set, settings_all, 8u);
	set[6] = (uint8_t)((RADIANT_LIGHT_MODE_BEACON << 2) | 2u);
	zassert_equal(radiant_light_master_rx(&main_lm, set), 0);
	/* The main runs its mode a few messages before the secondary. */
	for (int i = 0; i < 5; i++) {
		light_event_ticks(&main_lm, &mclk, t);
		t += P;
	}
	zassert_equal(radiant_light_master_rx(&sec_lm, set), 0);

	/* shared_open(): the first frame is loaded with no tick. */
	zassert_equal(radiant_light_master_next_shared(&main_lm, body, &acked), 0);
	for (int k = 0; k < 40; k++) {
		bool marker = radiant_light_phase_decode(body, &ph) == 0;

		/* `body` goes on air at t; the secondary hears it 200 us
		 * on (the core passes it frames for index 2 and for 0). */
		if (body[0] == 0u || body[0] == 2u) {
			(void)light_secondary_rx(&sec_lm, &sclk, t + 200u, body);
		}
		/* The main's EVENT_TX for it, 400 us on, loads the next. */
		zassert_equal(light_main_shared_tx(&main_lm, &mclk, t + 400u, body, &acked), 0);
		aligned = aligned || marker;
		if (aligned) {
			uint64_t pm = pos_us(&main_lm, &mclk, t + 1000u);
			uint64_t ps = pos_us(&sec_lm, &sclk, t + 1000u);
			uint64_t d = pm > ps ? pm - ps : ps - pm;

			zassert_true(d < P / 8u,
				     "message %d: secondary %s the main by %u us", k,
				     ps < pm ? "behind" : "ahead of", (unsigned int)d);
			/* Each from its own last tick (200 us apart). */
			for (uint32_t us = 0u; us < P; us += 5000u) {
				zassert_equal(radiant_light_master_level(&main_lm, us, NULL),
					      radiant_light_master_level(&sec_lm, us, NULL),
					      "message %d, %u us", k, us);
			}
		}
		t += P;
	}
	zassert_true(aligned, "no phase marker in 40 messages");
}

/* main.c's BUILD_ASSERT: every mode BIKE_LIGHT_MODE_ADVERTISED takes, init
 * takes as the power-up mode, and no other. */
ZTEST(light_glue, test_initial_mode_check_matches_init)
{
	for (int m = 0; m <= 63; m++) {
		struct radiant_light_master_cfg cfg = app_cfg((uint8_t)m);
		bool ok = radiant_light_master_init(&main_lm, &cfg) == 0;

		zassert_equal(ok, (bool)BIKE_LIGHT_MODE_ADVERTISED(m), "mode %d", m);
	}
	zassert_true(BIKE_LIGHT_MODE_ADVERTISED(0));
	zassert_false(BIKE_LIGHT_MODE_ADVERTISED(2), "the reviewer's example");
	zassert_false(BIKE_LIGHT_MODE_ADVERTISED(RADIANT_LIGHT_MODE_BRAKE_ONLY), "opt-in");
}

ZTEST_SUITE(light_glue, NULL, NULL, NULL, NULL, NULL);
