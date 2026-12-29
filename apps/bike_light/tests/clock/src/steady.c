/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/bike_light/src/light_glue.h and
 * radiant_light_master.
 *
 * A steady-only light (CONFIG_BIKE_LIGHT_STEADY_ONLY), here with dimming and
 * the brake-only mode: it advertises no flashing mode, and nothing a
 * controller, the button, the mode kept in flash or a network does makes its
 * output change with time.
 */

#define CONFIG_BIKE_LIGHT_PWM             1
#define CONFIG_BIKE_LIGHT_STEADY_ONLY     1
#define CONFIG_BIKE_LIGHT_BRAKE_ONLY_MODE 1

#include <zephyr/ztest.h>

#include <errno.h>
#include <string.h>

#include "light_button.h"
#include "light_glue.h"
#include "light_last.h"

#define P LIGHT_CLOCK_PERIOD_US

/* CONFIG_BIKE_LIGHT_BUTTON_MODES and LIGHT_BUTTON_MODES of such a light. */
static const uint8_t button_modes[] = {1u, 3u, 5u};

static struct radiant_light_master lm;
static struct radiant_light_master main_lm;

static void start(struct radiant_light_master *m, uint8_t initial_mode)
{
	struct radiant_light_master_cfg c;

	memset(&c, 0, sizeof(c));
	c.light_type = RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT;
	c.std_modes = BIKE_LIGHT_STD_MODES;
	c.beacon_modes = BIKE_LIGHT_BEACON_MODES;
	c.brake_only_mode = BIKE_LIGHT_BRAKE_ONLY;
	c.sync_brake = true;
	c.intensity_capable = true;
	c.battery_capacity = 0xFFu;
	c.battery = RADIANT_PROFILE_LIGHT_BATTERY_GOOD;
	c.initial_mode = initial_mode;
	c.device_number = 25738u;
	c.trans_type = 0x75u;
	zassert_equal(radiant_light_master_init(m, &c), 0);
}

/* The output, sampled for 4 s (two of the slow flash's periods), is one level. */
static void assert_steady(struct radiant_light_master *m, const char *how, int v)
{
	uint8_t first = radiant_light_master_output(m, 0u);

	for (int msg = 0; msg < 33; msg++) {
		for (uint32_t us = 0u; us < P; us += 5000u) {
			zassert_equal(radiant_light_master_output(m, us), first,
				      "%s %d: flashes, mode %u", how, v, m->mode);
		}
		radiant_light_master_tick(m);
	}
	zassert_true(BIKE_LIGHT_MODE_ADVERTISED(m->mode), "%s %d: mode %u", how, v, m->mode);
}

static void settings(uint8_t *b, uint8_t mode, uint8_t brake)
{
	static const uint8_t all[8] = {0x22, 0x00, 0xF8, 0x84, 0x04, 0x10, 0x02, 0xFF};

	memcpy(b, all, 8u);
	b[5] = (uint8_t)(0x10u | (brake << 2));
	b[6] = (uint8_t)((mode << 2) | 2u); /* low beam: not "off" */
}

static void connect(uint8_t *b, uint8_t index, uint8_t n, uint8_t state)
{
	struct radiant_profile_light_connect c = {
		.light_index = index,
		.n_secondaries = n,
		.controller_id = 4u,
		.state = state,
		.light_type = RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT,
		.main_device = 25738u,
		.main_trans = 0x76u,
	};

	zassert_equal(radiant_profile_light_encode_connect(&c, b), 0);
}

ZTEST(light_steady, test_advertises_nothing_that_flashes)
{
	static const uint8_t gone[] = {6u, 7u, RADIANT_LIGHT_MODE_BEACON_STEADY,
				       RADIANT_LIGHT_MODE_BEACON};
	struct radiant_profile_light_caps caps;
	struct radiant_profile_light_mode_desc d;
	uint8_t b[8];

	start(&lm, 1u);
	do {
		radiant_light_master_next(&lm, b);
	} while (b[0] != RADIANT_PROFILE_LIGHT_PAGE_CAPS);
	zassert_equal(radiant_profile_light_decode_caps(b, &caps), 0);
	zassert_equal(caps.std_modes,
		      RADIANT_PROFILE_LIGHT_MODE_BIT(1) | RADIANT_PROFILE_LIGHT_MODE_BIT(2) |
		      RADIANT_PROFILE_LIGHT_MODE_BIT(3) | RADIANT_PROFILE_LIGHT_MODE_BIT(4) |
		      RADIANT_PROFILE_LIGHT_MODE_BIT(5));
	zassert_equal(caps.n_modes, 6u, "and mode 61");
	for (size_t i = 0u; i < ARRAY_SIZE(gone); i++) {
		zassert_equal(radiant_light_master_mode_desc(&lm, gone[i], &d), -ENOTSUP);
		zassert_false(BIKE_LIGHT_MODE_ADVERTISED(gone[i]), "mode %u", gone[i]);
	}
	for (uint8_t m = 1u; m <= 63u; m++) {
		if (radiant_light_master_mode_desc(&lm, m, &d) == 0) {
			zassert_equal(d.pattern, RADIANT_PROFILE_LIGHT_PATTERN_STEADY, "mode %u", m);
		}
	}
}

ZTEST(light_steady, test_no_command_makes_it_flash)
{
	uint8_t b[8];

	for (int m = 0; m <= 63; m++) {
		bool ok = BIKE_LIGHT_MODE_ADVERTISED(m);

		start(&lm, 1u);
		zassert_equal(radiant_light_master_set_local_mode(&lm, (uint8_t)m),
			      ok ? 0 : -ENOTSUP, "mode %d", m);
		assert_steady(&lm, "button", m);

		start(&lm, 1u);
		settings(b, (uint8_t)m, 0u);
		zassert_equal(radiant_light_master_rx(&lm, b), ok ? 0 : -ENOTSUP, "mode %d", m);
		zassert_equal(lm.mode, ok && m != 0 ? m : 1, "refused: the mode stays");
		assert_steady(&lm, "page 34", m);

		/* Power-up, also with a mode kept from a build that flashed. */
		if (ok) {
			start(&lm, (uint8_t)m);
			assert_steady(&lm, "power-up", m);
		}
	}
}

ZTEST(light_steady, test_button_and_kept_mode)
{
	struct light_last last;

	for (int m = 0; m <= 63; m++) {
		uint8_t next = light_button_next(button_modes, sizeof(button_modes),
						 (uint8_t)m, 0u);

		start(&lm, 1u);
		zassert_equal(radiant_light_master_set_local_mode(&lm, next), 0);
		assert_steady(&lm, "press from", m);
	}
	/* Flash still has a flash mode: start_mode() does not take it. */
	for (uint8_t kept = 6u; kept <= 7u; kept++) {
		light_last_init(&last, kept);
		zassert_false(BIKE_LIGHT_MODE_ADVERTISED(last.mode));
	}
	light_last_init(&last, RADIANT_LIGHT_MODE_BEACON);
	zassert_false(BIKE_LIGHT_MODE_ADVERTISED(last.mode));
}

ZTEST(light_steady, test_connect_states)
{
	uint8_t b[8];

	for (uint8_t from = 0u; from <= 1u; from++) {
		for (uint8_t state = 0u; state <= 3u; state++) {
			start(&lm, from);
			connect(b, 1u, 0xFFu, state);
			zassert_equal(radiant_light_master_rx(&lm, b), 0);
			assert_steady(&lm, "connect state", state);
			if (state == RADIANT_PROFILE_LIGHT_CONNECT_STATE_FLASHING) {
				zassert_equal(lm.mode, from, "no flash mode to take: kept");
			}
		}
	}
}

ZTEST(light_steady, test_brake_shows_steady)
{
	static const uint8_t modes[] = {5u, RADIANT_LIGHT_MODE_BRAKE_ONLY};
	uint8_t b[8];

	for (size_t i = 0u; i < ARRAY_SIZE(modes); i++) {
		start(&lm, modes[i]);
		settings(b, 0u, 1u);
		zassert_equal(radiant_light_master_rx(&lm, b), 0);
		zassert_equal(radiant_light_master_output(&lm, 0u),
			      RADIANT_PROFILE_LIGHT_LEVEL_HIGH);
		assert_steady(&lm, "brake", modes[i]);
	}
}

/* Under a main light in a flash mode, the marker moves a steady secondary's
 * pattern clock and nothing else. */
ZTEST(light_steady, test_secondary_under_a_flashing_main)
{
	const struct radiant_light_phase ph = {.mode = 6u, .net_count = 1234u, .sub = 77u};
	struct radiant_light_action_args a;
	uint8_t b[8];

	start(&lm, 1u);
	connect(b, 2u, 0xFFu, RADIANT_PROFILE_LIGHT_CONNECT_STATE_FLASHING);
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_OPEN_SHARED_SLAVE);
	zassert_equal(radiant_light_phase_encode(&ph, b), 0);
	zassert_equal(radiant_light_master_rx_shared(&lm, b), 0);
	assert_steady(&lm, "marker", 6);

	/* The main's forwarded flash command: refused here. */
	settings(b, 6u, 0u);
	zassert_equal(radiant_profile_light_to_shared(b), 0);
	zassert_equal(radiant_light_master_rx_shared(&lm, b), -ENOTSUP);
	zassert_equal(lm.mode, 1u);
	assert_steady(&lm, "forwarded", 6);
}

/* A steady-only main still passes a flash mode on, for a light that has it,
 * and keeps its own. */
ZTEST(light_steady, test_main_forwards_and_stays_steady)
{
	uint8_t set[8];
	uint8_t b[8];
	bool acked;

	start(&main_lm, 3u);
	connect(b, 1u, 1u, RADIANT_PROFILE_LIGHT_CONNECT_STATE_KEEP);
	zassert_equal(radiant_light_master_rx(&main_lm, b), 0);
	settings(set, 6u, 0u);
	zassert_equal(radiant_light_master_rx(&main_lm, set), 0);
	zassert_equal(main_lm.mode, 3u);
	assert_steady(&main_lm, "main", 6);

	zassert_equal(radiant_light_master_next_shared(&main_lm, b, &acked), 0);
	zassert_equal(radiant_profile_light_to_shared(set), 0);
	zassert_mem_equal(b, set, 8u, "forwarded as the controller sent it");
}

ZTEST_SUITE(light_steady, NULL, NULL, NULL, NULL, NULL);
