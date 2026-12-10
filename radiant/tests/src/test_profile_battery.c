/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The runtime battery setters: every master that carries ANT+ page 82 (hr,
 * power, rd, radar, tracker, controls) puts the battery given to its
 * _set_battery() on the air from then on, not the cfg.battery it was
 * initialised with; and the SDM master's battery code lands in the status
 * byte with the use state kept.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_controls.h>
#include <radiant/radiant_profile_hr.h>
#include <radiant/radiant_profile_power.h>
#include <radiant/radiant_profile_radar.h>
#include <radiant/radiant_profile_rd.h>
#include <radiant/radiant_profile_sdm.h>
#include <radiant/radiant_profile_tracker.h>

#define SLOTS_MAX 4000

static const struct radiant_profile_common_battery runtime_batt = {
	.operating_time = 0x0A0B0Cu,
	.fractional_voltage = 0x80u,
	.coarse_voltage = 3u,
	.status = RADIANT_PROFILE_COMMON_BATTERY_LOW,
	.resolution_16s = false,
	.battery_count = 2u, /* battery 1 of 2: byte 2 = 0x12 */
	.battery_index = 1u,
};

static void id_fill(struct radiant_profile_common_id *id)
{
	id->manufacturer_id = 0x00FFu;
	id->model_number = 1u;
	id->sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	id->serial_number = RADIANT_PROFILE_COMMON_INVALID_U32;
}

/* The init-time battery, which must NOT be what goes out after the setter. */
static void stale_batt(struct radiant_profile_common_battery *b)
{
	memset(b, 0, sizeof(*b));
	b->coarse_voltage = 2u;
	b->status = RADIANT_PROFILE_COMMON_BATTERY_GOOD;
}

static void check_82(const uint8_t *body)
{
	uint8_t want[8];

	zassert_ok(radiant_profile_common_82(&runtime_batt, want));
	zassert_mem_equal(body, want, 8, "page 82 is the runtime battery");
}

/* Runs `next` until a page 82 comes out; fails if none does. */
#define FIND_82(next_expr, body)                                                   \
	do {                                                                       \
		bool found_ = false;                                               \
		for (int i_ = 0; i_ < SLOTS_MAX && !found_; i_++) {               \
			(void)(next_expr);                                         \
			found_ = ((body)[0] == RADIANT_PROFILE_COMMON_PAGE_82);    \
		}                                                                  \
		zassert_true(found_, "no page 82 in %d slots", SLOTS_MAX);        \
	} while (0)

ZTEST_SUITE(radiant_profile_battery, NULL, NULL, NULL, NULL, NULL);

ZTEST(radiant_profile_battery, test_hr_set_battery)
{
	struct radiant_profile_hr hr;
	struct radiant_profile_hr_cfg cfg;
	uint8_t body[8];

	memset(&cfg, 0, sizeof(cfg));
	id_fill(&cfg.id);
	cfg.common_82_every = 2u;
	stale_batt(&cfg.battery);
	zassert_ok(radiant_profile_hr_init(&hr, &cfg));
	radiant_profile_hr_set_battery(&hr, &runtime_batt);
	FIND_82(radiant_profile_hr_next(&hr, 0u, body), body);
	check_82(body);
	/* NULLs are ignored. */
	radiant_profile_hr_set_battery(&hr, NULL);
	radiant_profile_hr_set_battery(NULL, &runtime_batt);
	FIND_82(radiant_profile_hr_next(&hr, 0u, body), body);
	check_82(body);
}

ZTEST(radiant_profile_battery, test_power_set_battery)
{
	struct radiant_profile_power pw;
	struct radiant_profile_power_cfg cfg;
	uint8_t body[8];

	memset(&cfg, 0, sizeof(cfg));
	id_fill(&cfg.id);
	cfg.pages[0] = RADIANT_PROFILE_POWER_PAGE_STANDARD;
	cfg.n_pages = 1u;
	cfg.common_82_every = 2u;
	stale_batt(&cfg.battery);
	zassert_ok(radiant_profile_power_init(&pw, &cfg));
	radiant_profile_power_set_battery(&pw, &runtime_batt);
	FIND_82(radiant_profile_power_next(&pw, 0u, body), body);
	check_82(body);
}

ZTEST(radiant_profile_battery, test_rd_set_battery)
{
	struct radiant_profile_rd rd;
	struct radiant_profile_rd_cfg cfg;
	uint8_t body[8];

	memset(&cfg, 0, sizeof(cfg));
	id_fill(&cfg.id);
	cfg.common_82_every = 2u;
	stale_batt(&cfg.battery);
	zassert_ok(radiant_profile_rd_init(&rd, &cfg));
	radiant_profile_rd_set_battery(&rd, &runtime_batt);
	FIND_82(radiant_profile_rd_next(&rd, body), body);
	check_82(body);
}

ZTEST(radiant_profile_battery, test_radar_set_battery)
{
	static struct radiant_profile_radar r;
	struct radiant_profile_radar_cfg cfg;
	uint8_t body[8];

	memset(&cfg, 0, sizeof(cfg));
	id_fill(&cfg.id);
	stale_batt(&cfg.battery);
	zassert_ok(radiant_profile_radar_init(&r, &cfg));
	radiant_profile_radar_set_battery(&r, &runtime_batt);
	FIND_82(radiant_profile_radar_next(&r, body), body);
	check_82(body);
}

ZTEST(radiant_profile_battery, test_tracker_set_battery)
{
	struct radiant_profile_tracker t;
	struct radiant_profile_tracker_cfg cfg;
	uint8_t body[8];

	memset(&cfg, 0, sizeof(cfg));
	id_fill(&cfg.id);
	cfg.common_82_every = 2u;
	stale_batt(&cfg.battery);
	zassert_ok(radiant_profile_tracker_init(&t, &cfg));
	radiant_profile_tracker_set_battery(&t, &runtime_batt);
	FIND_82(radiant_profile_tracker_next(&t, body), body);
	check_82(body);
}

ZTEST(radiant_profile_battery, test_controls_set_battery)
{
	struct radiant_profile_controls ctrl;
	struct radiant_profile_controls_cfg cfg;
	uint8_t body[8];

	memset(&cfg, 0, sizeof(cfg));
	id_fill(&cfg.id);
	cfg.serial_number = RADIANT_PROFILE_CONTROLS_SERIAL_UNKNOWN;
	cfg.common_82_every = 2u;
	stale_batt(&cfg.battery);
	zassert_ok(radiant_profile_controls_init(&ctrl, &cfg));
	radiant_profile_controls_set_battery(&ctrl, &runtime_batt);
	FIND_82(radiant_profile_controls_next(&ctrl, body), body);
	check_82(body);
}

ZTEST(radiant_profile_battery, test_sdm_set_battery_keeps_use_state)
{
	struct radiant_profile_sdm sdm;
	struct radiant_profile_sdm_cfg cfg;
	uint8_t body[8];
	uint8_t loc, batt, health, use;
	bool found = false;

	memset(&cfg, 0, sizeof(cfg));
	id_fill(&cfg.id);
	cfg.location = RADIANT_PROFILE_SDM_LOC_LACES;
	cfg.battery = RADIANT_PROFILE_SDM_BATTERY_NEW;
	cfg.health = RADIANT_PROFILE_SDM_HEALTH_OK;
	zassert_ok(radiant_profile_sdm_init(&sdm, &cfg));
	radiant_profile_sdm_set_motion(&sdm, 3000u, 80u, 0u, true);

	radiant_profile_sdm_set_battery(&sdm, RADIANT_PROFILE_SDM_BATTERY_LOW);

	for (int i = 0; i < SLOTS_MAX && !found; i++) {
		(void)radiant_profile_sdm_next(&sdm, body);
		found = (body[0] == RADIANT_PROFILE_SDM_PAGE_BASE);
	}
	zassert_true(found, "no page 2");
	radiant_profile_sdm_status_split(body[7], &loc, &batt, &health, &use);
	zassert_equal(batt, RADIANT_PROFILE_SDM_BATTERY_LOW);
	zassert_equal(use, RADIANT_PROFILE_SDM_USE_ACTIVE, "use state kept");
	zassert_equal(loc, RADIANT_PROFILE_SDM_LOC_LACES);
	zassert_equal(health, RADIANT_PROFILE_SDM_HEALTH_OK);

	/* The next set_motion keeps the new battery. */
	radiant_profile_sdm_set_motion(&sdm, 3000u, 80u, 0u, false);
	radiant_profile_sdm_status_split(sdm.supp.status, NULL, &batt, NULL, &use);
	zassert_equal(batt, RADIANT_PROFILE_SDM_BATTERY_LOW);
	zassert_equal(use, RADIANT_PROFILE_SDM_USE_INACTIVE);

	/* Only two bits. */
	radiant_profile_sdm_set_battery(&sdm, 0xFEu);
	radiant_profile_sdm_status_split(sdm.supp.status, NULL, &batt, NULL, NULL);
	zassert_equal(batt, 2u);
	radiant_profile_sdm_set_battery(NULL, 1u);
}
