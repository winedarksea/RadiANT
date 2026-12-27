/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_profile_rd_session.c - the Running Dynamics session-leader machines
 * (D00001679 Rev 1.1 section 4.4): the HR-RD strap (Fig 4-5), the HR-RD
 * display (Fig 4-6) and the standalone pod display (Fig 4-4), plus the HR
 * master's page 4 byte [1] and page 70 hooks the strap needs.
 */

#include <zephyr/ztest.h>

#include <string.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_hr.h>
#include <radiant/radiant_profile_rd.h>
#include <radiant/radiant_profile_rd_session.h>

#define LEADER 0x00ABCDEFu

static void open_cmd(uint8_t *body, uint32_t leader, uint8_t freq)
{
	zassert_equal(radiant_profile_rd_encode_open_channel(leader, freq,
							     RADIANT_PROFILE_RD_PERIOD_HR_RD,
							     body), 0);
}

static enum radiant_profile_rd_session_action
ping(struct radiant_profile_rd_session *s, uint32_t now)
{
	uint8_t body[8];

	zassert_equal(radiant_profile_rd_encode_speed(RADIANT_PROFILE_RD_SPEED_INVALID, body), 0);
	return radiant_profile_rd_session_on_backchannel(s, body, now);
}

/* ── The strap ──────────────────────────────────────────────────────────── */

ZTEST(radiant_profile_rd_session, test_open_latches_the_leader)
{
	struct radiant_profile_rd_session s;
	uint8_t body[8];

	radiant_profile_rd_session_init(&s);
	zassert_equal(radiant_profile_rd_session_rf_enum(&s), 0u);

	open_cmd(body, LEADER, RADIANT_PROFILE_RD_RF_2475);
	zassert_equal(radiant_profile_rd_session_on_open_cmd(&s, body, 100u),
		      RADIANT_PROFILE_RD_SESSION_OPEN);
	zassert_equal(s.rf_freq, 75u);
	zassert_equal(s.leader_24, LEADER);
	/* The unsorted enumeration: 2475 MHz is code 3. */
	zassert_equal(radiant_profile_rd_session_rf_enum(&s), RADIANT_PROFILE_RD_RF_ENUM_2475);
}

ZTEST(radiant_profile_rd_session, test_invalid_open_commands_are_ignored)
{
	struct radiant_profile_rd_session s;
	uint8_t body[8];

	radiant_profile_rd_session_init(&s);

	open_cmd(body, LEADER, RADIANT_PROFILE_RD_RF_2439);
	body[4] = 0x1Fu; /* device type */
	zassert_equal(radiant_profile_rd_session_on_open_cmd(&s, body, 0u),
		      RADIANT_PROFILE_RD_SESSION_NONE);

	open_cmd(body, LEADER, RADIANT_PROFILE_RD_RF_2439);
	body[5] = 57u; /* not one of the four */
	zassert_equal(radiant_profile_rd_session_on_open_cmd(&s, body, 0u),
		      RADIANT_PROFILE_RD_SESSION_NONE);

	open_cmd(body, LEADER, RADIANT_PROFILE_RD_RF_2439);
	body[6] = 0x00u; /* period 0x1F00, not 8070 */
	zassert_equal(radiant_profile_rd_session_on_open_cmd(&s, body, 0u),
		      RADIANT_PROFILE_RD_SESSION_NONE);

	open_cmd(body, LEADER, RADIANT_PROFILE_RD_RF_2439);
	body[0] = 0x4Bu;
	zassert_equal(radiant_profile_rd_session_on_open_cmd(&s, body, 0u),
		      RADIANT_PROFILE_RD_SESSION_NONE);

	zassert_false(s.open);
	zassert_equal(radiant_profile_rd_session_rf_enum(&s), 0u);
}

ZTEST(radiant_profile_rd_session, test_open_cmd_toggle_and_reset_leader)
{
	struct radiant_profile_rd_session s;
	uint8_t body[8];

	/* Leader id 0 is the strap's own "reset" value: refused. */
	radiant_profile_rd_session_init(&s);
	open_cmd(body, 0u, RADIANT_PROFILE_RD_RF_2439);
	zassert_equal(radiant_profile_rd_session_on_open_cmd(&s, body, 0u),
		      RADIANT_PROFILE_RD_SESSION_NONE);
	zassert_false(s.open);

	/* The heart-rate channel's toggle bit set on the display's 0x4A. */
	open_cmd(body, LEADER, RADIANT_PROFILE_RD_RF_2439);
	body[0] |= 0x80u;
	zassert_equal(radiant_profile_rd_session_on_open_cmd(&s, body, 0u),
		      RADIANT_PROFILE_RD_SESSION_OPEN);
	zassert_equal(s.rf_freq, 39u);
}

ZTEST(radiant_profile_rd_session, test_second_display_is_ignored)
{
	struct radiant_profile_rd_session s;
	uint8_t body[8];

	radiant_profile_rd_session_init(&s);
	open_cmd(body, LEADER, RADIANT_PROFILE_RD_RF_2403);
	zassert_equal(radiant_profile_rd_session_on_open_cmd(&s, body, 0u),
		      RADIANT_PROFILE_RD_SESSION_OPEN);

	open_cmd(body, 0x000102u, RADIANT_PROFILE_RD_RF_2461);
	zassert_equal(radiant_profile_rd_session_on_open_cmd(&s, body, 10u),
		      RADIANT_PROFILE_RD_SESSION_NONE);
	zassert_equal(s.leader_24, LEADER);
	zassert_equal(s.rf_freq, 3u);
}

ZTEST(radiant_profile_rd_session, test_no_first_ping_closes_at_30_s)
{
	struct radiant_profile_rd_session s;
	uint8_t body[8];

	radiant_profile_rd_session_init(&s);
	open_cmd(body, LEADER, RADIANT_PROFILE_RD_RF_2439);
	zassert_equal(radiant_profile_rd_session_on_open_cmd(&s, body, 1000u),
		      RADIANT_PROFILE_RD_SESSION_OPEN);

	zassert_equal(radiant_profile_rd_session_tick(&s, 30999u),
		      RADIANT_PROFILE_RD_SESSION_NONE);
	zassert_equal(radiant_profile_rd_session_tick(&s, 31000u),
		      RADIANT_PROFILE_RD_SESSION_CLOSE);
	zassert_false(s.open);
	zassert_equal(radiant_profile_rd_session_rf_enum(&s), 0u);
	/* Released: a new display can open it. */
	open_cmd(body, 0x000102u, RADIANT_PROFILE_RD_RF_2461);
	zassert_equal(radiant_profile_rd_session_on_open_cmd(&s, body, 31001u),
		      RADIANT_PROFILE_RD_SESSION_OPEN);
}

ZTEST(radiant_profile_rd_session, test_ping_loss_closes_at_10_s)
{
	struct radiant_profile_rd_session s;
	uint8_t body[8];

	radiant_profile_rd_session_init(&s);
	open_cmd(body, LEADER, RADIANT_PROFILE_RD_RF_2439);
	zassert_equal(radiant_profile_rd_session_on_open_cmd(&s, body, 0u),
		      RADIANT_PROFILE_RD_SESSION_OPEN);
	zassert_equal(ping(&s, 20000u), RADIANT_PROFILE_RD_SESSION_NONE);

	/* After the first ping the limit is 10 s, not 30 s. */
	zassert_equal(radiant_profile_rd_session_tick(&s, 29999u),
		      RADIANT_PROFILE_RD_SESSION_NONE);
	zassert_equal(ping(&s, 29999u), RADIANT_PROFILE_RD_SESSION_NONE);
	zassert_equal(radiant_profile_rd_session_tick(&s, 39998u),
		      RADIANT_PROFILE_RD_SESSION_NONE);
	zassert_equal(radiant_profile_rd_session_tick(&s, 39999u),
		      RADIANT_PROFILE_RD_SESSION_CLOSE);
}

ZTEST(radiant_profile_rd_session, test_timers_survive_clock_wrap)
{
	struct radiant_profile_rd_session s;
	uint8_t body[8];

	radiant_profile_rd_session_init(&s);
	open_cmd(body, LEADER, RADIANT_PROFILE_RD_RF_2439);
	zassert_equal(radiant_profile_rd_session_on_open_cmd(&s, body, 0xFFFFFC18u),
		      RADIANT_PROFILE_RD_SESSION_OPEN); /* 1 s before the wrap */
	zassert_equal(radiant_profile_rd_session_tick(&s, 28999u),
		      RADIANT_PROFILE_RD_SESSION_NONE);
	zassert_equal(radiant_profile_rd_session_tick(&s, 29000u),
		      RADIANT_PROFILE_RD_SESSION_CLOSE);
}

ZTEST(radiant_profile_rd_session, test_close_session_page_closes)
{
	struct radiant_profile_rd_session s;
	uint8_t body[8];
	uint8_t close[8] = { RADIANT_PROFILE_RD_PAGE_CLOSE_SESSION, 0xFF, 0xFF, 0xFF,
			     0xFF, 0xFF, 0xFF, 0xFF };

	radiant_profile_rd_session_init(&s);
	/* While closed, 0x4B is nothing. */
	zassert_equal(radiant_profile_rd_session_on_backchannel(&s, close, 0u),
		      RADIANT_PROFILE_RD_SESSION_NONE);

	open_cmd(body, LEADER, RADIANT_PROFILE_RD_RF_2439);
	zassert_equal(radiant_profile_rd_session_on_open_cmd(&s, body, 0u),
		      RADIANT_PROFILE_RD_SESSION_OPEN);
	zassert_equal(radiant_profile_rd_session_on_backchannel(&s, close, 5u),
		      RADIANT_PROFILE_RD_SESSION_CLOSE);
	zassert_false(s.open);
}

ZTEST(radiant_profile_rd_session, test_end_from_outside)
{
	struct radiant_profile_rd_session s;
	uint8_t body[8];

	radiant_profile_rd_session_init(&s);
	zassert_equal(radiant_profile_rd_session_end(&s), RADIANT_PROFILE_RD_SESSION_NONE);
	open_cmd(body, LEADER, RADIANT_PROFILE_RD_RF_2439);
	(void)radiant_profile_rd_session_on_open_cmd(&s, body, 0u);
	zassert_equal(radiant_profile_rd_session_end(&s), RADIANT_PROFILE_RD_SESSION_CLOSE);
	zassert_equal(radiant_profile_rd_session_rf_enum(&s), 0u);
}

ZTEST(radiant_profile_rd_session, test_open_cmd_reply_body)
{
	struct radiant_profile_rd_session s;
	uint8_t body[8];
	const uint8_t closed[8] = { 0x4A, 0x00, 0x00, 0x00, 0x1E, 0xFF, 0x86, 0x1F };
	const uint8_t open[8] = { 0x4A, 0xEF, 0xCD, 0xAB, 0x1E, 61, 0x86, 0x1F };

	radiant_profile_rd_session_init(&s);
	zassert_equal(radiant_profile_rd_session_open_cmd_body(&s, body), 0);
	zassert_mem_equal(body, closed, 8);

	open_cmd(body, LEADER, RADIANT_PROFILE_RD_RF_2461);
	(void)radiant_profile_rd_session_on_open_cmd(&s, body, 0u);
	memset(body, 0, sizeof(body));
	zassert_equal(radiant_profile_rd_session_open_cmd_body(&s, body), 0);
	zassert_mem_equal(body, open, 8);
}

/* ── The HR master hooks ────────────────────────────────────────────────── */

static int build_4a(uint8_t page, uint8_t *body, void *user)
{
	if (page != RADIANT_PROFILE_RD_PAGE_OPEN_CHANNEL) {
		return -ENOTSUP;
	}
	return radiant_profile_rd_session_open_cmd_body(user, body);
}

static void hr_init(struct radiant_profile_hr *hr, struct radiant_profile_rd_session *s)
{
	struct radiant_profile_hr_cfg cfg;

	memset(&cfg, 0, sizeof(cfg));
	cfg.id.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	cfg.id.serial_number = RADIANT_PROFILE_COMMON_INVALID_U32;
	if (s != NULL) {
		cfg.request_page = build_4a;
		cfg.request_user = s;
	}
	zassert_equal(radiant_profile_hr_init(hr, &cfg), 0);
}

ZTEST(radiant_profile_rd_session, test_hr_page4_byte1)
{
	struct radiant_profile_hr hr;
	uint8_t body[8];

	hr_init(&hr, NULL);
	(void)radiant_profile_hr_next(&hr, 0u, body);
	zassert_equal(body[0] & 0x7Fu, RADIANT_PROFILE_HR_PAGE_PREVIOUS_BEAT);
	zassert_equal(body[1], 0xFFu, "a plain strap keeps 0xFF");

	/* An RD-capable strap with its RD channel closed says 0, not 0xFF. */
	radiant_profile_hr_set_page4_byte1(&hr, 0u);
	(void)radiant_profile_hr_next(&hr, 0u, body);
	zassert_equal(body[1], 0u);
	radiant_profile_hr_set_page4_byte1(&hr, RADIANT_PROFILE_RD_RF_ENUM_2461);
	(void)radiant_profile_hr_next(&hr, 0u, body);
	zassert_equal(body[1], 4u);
}

ZTEST(radiant_profile_rd_session, test_hr_page70_returns_4a_with_toggle)
{
	struct radiant_profile_hr hr;
	struct radiant_profile_rd_session s;
	uint8_t body[8];
	uint8_t req[8];
	int     seen = 0;

	radiant_profile_rd_session_init(&s);
	hr_init(&hr, &s);
	open_cmd(body, LEADER, RADIANT_PROFILE_RD_RF_2439);
	(void)radiant_profile_rd_session_on_open_cmd(&s, body, 0u);

	zassert_equal(radiant_profile_hr_request(&hr, 0x10u, 1u), -ENOTSUP);
	zassert_equal(radiant_profile_common_encode_70(RADIANT_PROFILE_RD_PAGE_OPEN_CHANNEL, 2u,
						       req), 0);

	/* Messages 0..3 have toggle 0, 4..7 toggle 1. Send three first, so
	 * the two copies (messages 3 and 4) straddle the flip and each must
	 * carry its own message's toggle. */
	for (int i = 0; i < 3; i++) {
		(void)radiant_profile_hr_next(&hr, 0u, body);
	}
	zassert_equal(radiant_profile_hr_handle_request(&hr, req), 0);
	for (int i = 0; i < 2; i++) {
		bool toggle = radiant_profile_hr_toggle(&hr);

		(void)radiant_profile_hr_next(&hr, 0u, body);
		zassert_equal(body[0] & 0x7Fu, RADIANT_PROFILE_RD_PAGE_OPEN_CHANNEL);
		zassert_equal((body[0] & 0x80u) != 0u, toggle);
		zassert_equal(body[1], 0xEFu);
		zassert_equal(body[5], 39u);
		seen++;
	}
	zassert_equal(seen, 2);
	(void)radiant_profile_hr_next(&hr, 0u, body);
	zassert_equal(body[0] & 0x7Fu, RADIANT_PROFILE_HR_PAGE_PREVIOUS_BEAT);

	/* Common pages 80/81 are served too. */
	zassert_equal(radiant_profile_hr_request(&hr, RADIANT_PROFILE_COMMON_PAGE_80, 1u), 0);
	(void)radiant_profile_hr_next(&hr, 0u, body);
	zassert_equal(body[0] & 0x7Fu, RADIANT_PROFILE_COMMON_PAGE_80);
}

/* What an Edge 1040 sends right after pairing: page 70 for 0x02 and 0x03, two
 * copies each, then 0x06, 0x07 and 0x09. */
ZTEST(radiant_profile_rd_session, test_hr_page70_returns_own_pages)
{
	struct radiant_profile_hr hr;
	uint8_t body[8];
	uint8_t want[8];
	uint8_t req[8] = {0x46u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x02u, 0x00u, 0x01u};

	hr_init(&hr, NULL);
	hr.cfg.manufacturer_id_8 = 0x21u;
	hr.cfg.serial_upper16 = 0x4332u;
	hr.cfg.hw_version = 0x54u;
	hr.cfg.sw_version = 0x65u;
	hr.cfg.model_number_8 = 0x76u;

	for (uint8_t page = 0u; page <= RADIANT_PROFILE_HR_PAGE_PREVIOUS_BEAT; page++) {
		req[6] = page;
		zassert_equal(radiant_profile_hr_handle_request(&hr, req), 0, "page %u", page);
		for (int i = 0; i < 2; i++) {
			bool toggle = radiant_profile_hr_toggle(&hr);

			(void)radiant_profile_hr_next(&hr, 0u, body);
			zassert_equal(body[0], page | (toggle ? 0x80u : 0u), "page %u", page);
		}
		if (page == RADIANT_PROFILE_HR_PAGE_MANUFACTURER) {
			zassert_equal(radiant_profile_hr_encode_manufacturer(
					      &hr, (body[0] & 0x80u) != 0u, want), 0);
			zassert_mem_equal(body, want, 8);
			zassert_equal(body[1], 0x21u);
			zassert_equal(body[2], 0x32u);
			zassert_equal(body[3], 0x43u);
		}
		if (page == RADIANT_PROFILE_HR_PAGE_PRODUCT) {
			zassert_equal(body[1], 0x54u);
			zassert_equal(body[2], 0x65u);
			zassert_equal(body[3], 0x76u);
		}
	}
	req[6] = 0x05u;
	zassert_equal(radiant_profile_hr_handle_request(&hr, req), -ENOTSUP);
}

/* One requested page, without the toggle. */
static void hr_ask(struct radiant_profile_hr *hr, uint8_t page, uint8_t *body)
{
	zassert_equal(radiant_profile_hr_request(hr, page, 1u), 0, "page %u", page);
	(void)radiant_profile_hr_next(hr, 0u, body);
	zassert_equal(body[0] & 0x7Fu, page);
}

ZTEST(radiant_profile_rd_session, test_hr_pages_6_7_9)
{
	const struct radiant_profile_common_battery batt = {
		.fractional_voltage = 0x80u,
		.coarse_voltage = 3u,
		.status = 2u, /* good */
	};
	struct radiant_profile_hr hr;
	uint8_t body[8];

	hr_init(&hr, NULL);
	radiant_profile_hr_beat(&hr, 0x1234u);
	radiant_profile_hr_set_computed(&hr, 72u);

	hr_ask(&hr, RADIANT_PROFILE_HR_PAGE_CAPABILITIES, body);
	zassert_mem_equal(&body[1], ((uint8_t[]){0xFFu, 0u, 0u, 0x34u, 0x12u, 1u, 72u}), 7);

	hr_ask(&hr, RADIANT_PROFILE_HR_PAGE_DEVICE_INFO, body);
	zassert_mem_equal(&body[1], ((uint8_t[]){0xFCu, 0xFFu, 0xFFu}), 3, "measured");
	hr.cfg.beats_computed = true;
	hr_ask(&hr, RADIANT_PROFILE_HR_PAGE_DEVICE_INFO, body);
	zassert_equal(body[1], 0xFDu, "computed");

	/* No battery known: refused. A level alone, then the voltage too. */
	zassert_equal(radiant_profile_hr_request(&hr, RADIANT_PROFILE_HR_PAGE_BATTERY, 1u),
		      -ENOTSUP);
	radiant_profile_hr_set_battery_level(&hr, 80u);
	hr_ask(&hr, RADIANT_PROFILE_HR_PAGE_BATTERY, body);
	zassert_mem_equal(&body[1], ((uint8_t[]){80u, 0xFFu, 0x7Fu}), 3);
	radiant_profile_hr_set_battery(&hr, &batt);
	hr_ask(&hr, RADIANT_PROFILE_HR_PAGE_BATTERY, body);
	zassert_mem_equal(&body[1], ((uint8_t[]){80u, 0x80u, 0x23u}), 3);
	radiant_profile_hr_set_battery_level(&hr, 101u);
	hr_ask(&hr, RADIANT_PROFILE_HR_PAGE_BATTERY, body);
	zassert_equal(body[1], 0xFFu, "a level above 100 is unknown");
}

/* The background pages in order; page 7 only joins once it has content. */
ZTEST(radiant_profile_rd_session, test_hr_background_rotation)
{
	static const uint8_t without[] = {0u, 1u, 2u, 3u, 6u, 0u, 1u, 2u, 3u, 6u, 0u};
	static const uint8_t with[] = {0u, 1u, 2u, 3u, 6u, 7u, 2u,
				       0u, 1u, 2u, 3u, 6u, 7u, 2u, 0u};
	struct radiant_profile_hr hr;
	uint8_t body[8];

	for (int battery = 0; battery <= 1; battery++) {
		const uint8_t *want = battery ? with : without;
		size_t n = battery ? ARRAY_SIZE(with) : ARRAY_SIZE(without);
		size_t got = 0;

		hr_init(&hr, NULL);
		if (battery) {
			radiant_profile_hr_set_battery_level(&hr, 50u);
		}
		for (int i = 0; i < 2000 && got < n; i++) {
			uint8_t page;

			(void)radiant_profile_hr_next(&hr, 0u, body);
			page = body[0] & 0x7Fu;
			if (page != RADIANT_PROFILE_HR_PAGE_PREVIOUS_BEAT && page < 0x50u) {
				zassert_equal(page, want[got], "battery %d, page %u of %u",
					      battery, page, (unsigned int)got);
				got++;
			}
		}
		zassert_equal(got, n);
	}
}

ZTEST(radiant_profile_rd_session, test_hr_request_keeps_background_cadence)
{
	struct radiant_profile_hr hr;
	uint8_t body[8];

	hr_init(&hr, NULL);
	zassert_equal(radiant_profile_hr_request(&hr, RADIANT_PROFILE_COMMON_PAGE_81, 5u), 0);
	for (int i = 0; i < 5; i++) {
		(void)radiant_profile_hr_next(&hr, 0u, body);
	}
	/* The request did not count as data pages. */
	zassert_equal(hr.data_pages, 0u);
}

/* ── The HR-RD display ──────────────────────────────────────────────────── */

static void hrrd_init(struct radiant_profile_rd_hrrd *d, bool passive)
{
	struct radiant_profile_rd_hrrd_cfg cfg = {
		.passive = passive,
		.leader_24 = LEADER,
		.rf_freq = RADIANT_PROFILE_RD_RF_2439,
	};

	zassert_equal(radiant_profile_rd_hrrd_init(d, &cfg), 0);
}

ZTEST(radiant_profile_rd_session, test_hrrd_init_refuses_bad_cfg)
{
	struct radiant_profile_rd_hrrd d;
	struct radiant_profile_rd_hrrd_cfg cfg = { .leader_24 = LEADER, .rf_freq = 57u };

	zassert_equal(radiant_profile_rd_hrrd_init(&d, &cfg), -EINVAL);
	cfg.rf_freq = 39u;
	cfg.leader_24 = 0u;
	zassert_equal(radiant_profile_rd_hrrd_init(&d, &cfg), -EINVAL);
	cfg.leader_24 = 0x1000000u;
	zassert_equal(radiant_profile_rd_hrrd_init(&d, &cfg), -EINVAL);
	cfg.passive = true; /* passive needs neither */
	zassert_equal(radiant_profile_rd_hrrd_init(&d, &cfg), 0);
}

/* Drive a display against the real strap machine, end to end. */
ZTEST(radiant_profile_rd_session, test_hrrd_full_handshake_against_strap)
{
	struct radiant_profile_rd_hrrd d;
	struct radiant_profile_rd_session s;
	struct radiant_profile_rd_hrrd_action act;
	uint8_t reply[8];
	uint32_t now = 1000u;

	radiant_profile_rd_session_init(&s);
	hrrd_init(&d, false);

	/* Strap is RD-capable and closed: byte [1] = 0. */
	radiant_profile_rd_hrrd_on_page4(&d, radiant_profile_rd_session_rf_enum(&s), now, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_SEND_OPEN_CMD);
	zassert_equal(radiant_profile_rd_session_on_open_cmd(&s, act.body, now),
		      RADIANT_PROFILE_RD_SESSION_OPEN);
	radiant_profile_rd_hrrd_on_open_cmd_result(&d, true, now);

	/* While waiting, another byte [1] = 0 page does not resend. */
	radiant_profile_rd_hrrd_on_page4(&d, 0u, now + 100u, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_NONE);

	now += 250u;
	radiant_profile_rd_hrrd_on_page4(&d, radiant_profile_rd_session_rf_enum(&s), now, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_OPEN_RD_SLAVE);
	zassert_equal(act.rf_freq, 39u);

	/* The first tick asks who leads, on page 70 for page 0x4A. */
	radiant_profile_rd_hrrd_tick(&d, now, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_REQUEST_4A);
	zassert_equal(act.body[0], 0x46u);
	zassert_equal(act.body[6], 0x4Au);
	zassert_equal(act.body[5], 0x01u, "broadcast, 6.10.1.2");

	/* The strap answers, with the HR toggle set on byte [0]. */
	zassert_equal(radiant_profile_rd_session_open_cmd_body(&s, reply), 0);
	reply[0] |= 0x80u;
	radiant_profile_rd_hrrd_on_open_cmd_reply(&d, reply);
	zassert_equal(d.state, RADIANT_PROFILE_RD_HRRD_LEADER);

	/* Ping at 1 Hz; the strap stays open as long as pings arrive. */
	for (int i = 0; i < 40; i++) {
		now += 500u;
		radiant_profile_rd_hrrd_tick(&d, now, &act);
		if (act.kind == RADIANT_PROFILE_RD_HRRD_PING) {
			zassert_equal(act.body[0], RADIANT_PROFILE_RD_PAGE_SPEED);
			(void)radiant_profile_rd_session_on_backchannel(&s, act.body, now);
		}
		zassert_equal(radiant_profile_rd_session_tick(&s, now),
			      RADIANT_PROFILE_RD_SESSION_NONE);
	}
	zassert_true(s.open);

	/* The strap closes (its timer, say): byte [1] back to 0 closes our
	 * slave too. */
	(void)radiant_profile_rd_session_end(&s);
	radiant_profile_rd_hrrd_on_page4(&d, 0u, now, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_CLOSE_RD_SLAVE);
}

ZTEST(radiant_profile_rd_session, test_hrrd_open_cmd_tries_are_bounded)
{
	struct radiant_profile_rd_hrrd d;
	struct radiant_profile_rd_hrrd_action act;
	int sends = 0;

	uint32_t last = 0u;

	hrrd_init(&d, false);
	for (int i = 0; i < 10; i++) {
		radiant_profile_rd_hrrd_on_page4(&d, 0u, (uint32_t)i * 250u, &act);
		if (act.kind == RADIANT_PROFILE_RD_HRRD_SEND_OPEN_CMD) {
			sends++;
			last = (uint32_t)i * 250u;
			radiant_profile_rd_hrrd_on_open_cmd_result(&d, false, last);
		}
	}
	zassert_equal(sends, RADIANT_PROFILE_RD_OPEN_CMD_TRIES);

	/* A round, not for ever: quiet until OPEN_ROUND_MS after the last
	 * attempt, then a fresh round (a strap back in range). */
	radiant_profile_rd_hrrd_on_page4(&d, 0u, last + RADIANT_PROFILE_RD_OPEN_ROUND_MS - 1u,
					 &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_NONE);
	radiant_profile_rd_hrrd_on_page4(&d, 0u, last + RADIANT_PROFILE_RD_OPEN_ROUND_MS, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_SEND_OPEN_CMD);
}

ZTEST(radiant_profile_rd_session, test_hrrd_lost_outcome_times_out)
{
	struct radiant_profile_rd_hrrd d;
	struct radiant_profile_rd_hrrd_action act;

	hrrd_init(&d, false);
	radiant_profile_rd_hrrd_on_page4(&d, 0u, 1000u, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_SEND_OPEN_CMD);
	/* No _on_open_cmd_result() ever comes. */
	radiant_profile_rd_hrrd_tick(&d, 1000u + RADIANT_PROFILE_RD_OPEN_WAIT_MS - 1u, &act);
	zassert_equal(d.state, RADIANT_PROFILE_RD_HRRD_SENDING);
	radiant_profile_rd_hrrd_tick(&d, 1000u + RADIANT_PROFILE_RD_OPEN_WAIT_MS, &act);
	zassert_equal(d.state, RADIANT_PROFILE_RD_HRRD_WAIT);
	radiant_profile_rd_hrrd_on_page4(&d, 0u, 1000u + RADIANT_PROFILE_RD_OPEN_WAIT_MS, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_SEND_OPEN_CMD);
}

ZTEST(radiant_profile_rd_session, test_hrrd_acked_but_never_opened_resends_after_wait)
{
	struct radiant_profile_rd_hrrd d;
	struct radiant_profile_rd_hrrd_action act;

	hrrd_init(&d, false);
	radiant_profile_rd_hrrd_on_page4(&d, 0u, 0u, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_SEND_OPEN_CMD);
	radiant_profile_rd_hrrd_on_open_cmd_result(&d, true, 0u);
	radiant_profile_rd_hrrd_tick(&d, RADIANT_PROFILE_RD_OPEN_WAIT_MS - 1u, &act);
	radiant_profile_rd_hrrd_on_page4(&d, 0u, RADIANT_PROFILE_RD_OPEN_WAIT_MS - 1u, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_NONE);
	radiant_profile_rd_hrrd_tick(&d, RADIANT_PROFILE_RD_OPEN_WAIT_MS, &act);
	radiant_profile_rd_hrrd_on_page4(&d, 0u, RADIANT_PROFILE_RD_OPEN_WAIT_MS, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_SEND_OPEN_CMD);
}

ZTEST(radiant_profile_rd_session, test_hrrd_another_leader_means_follow)
{
	struct radiant_profile_rd_hrrd d;
	struct radiant_profile_rd_hrrd_action act;
	uint8_t reply[8];
	uint32_t now = 0u;
	int requests = 0;

	hrrd_init(&d, false);
	/* A watch already leads: byte [1] names a frequency from the start,
	 * so we never send page 0x4A. */
	radiant_profile_rd_hrrd_on_page4(&d, RADIANT_PROFILE_RD_RF_ENUM_2403, now, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_OPEN_RD_SLAVE);
	zassert_equal(act.rf_freq, 3u);

	open_cmd(reply, 0x000777u, RADIANT_PROFILE_RD_RF_2403);
	radiant_profile_rd_hrrd_tick(&d, now, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_REQUEST_4A);
	radiant_profile_rd_hrrd_on_open_cmd_reply(&d, reply);
	zassert_equal(d.state, RADIANT_PROFILE_RD_HRRD_FOLLOW);
	for (int i = 0; i < 20; i++) {
		now += 500u;
		radiant_profile_rd_hrrd_tick(&d, now, &act);
		zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_NONE, "a follower is silent");
	}

	/* No reply at all: at most REQUEST_4A_TRIES requests, then follow. */
	hrrd_init(&d, false);
	radiant_profile_rd_hrrd_on_page4(&d, RADIANT_PROFILE_RD_RF_ENUM_2403, 0u, &act);
	for (now = 0u; now < 10000u; now += 100u) {
		radiant_profile_rd_hrrd_tick(&d, now, &act);
		if (act.kind == RADIANT_PROFILE_RD_HRRD_REQUEST_4A) {
			requests++;
		}
	}
	zassert_equal(requests, RADIANT_PROFILE_RD_REQUEST_4A_TRIES);
	zassert_equal(d.state, RADIANT_PROFILE_RD_HRRD_FOLLOW);
}

ZTEST(radiant_profile_rd_session, test_hrrd_passive_never_transmits)
{
	struct radiant_profile_rd_hrrd d;
	struct radiant_profile_rd_hrrd_action act;
	uint8_t reply[8];
	const uint8_t seq[] = { 0u, 0u, 2u, 2u, 0u, 0xFFu, 3u, 4u, 0u };

	hrrd_init(&d, true);
	for (uint32_t i = 0u; i < sizeof(seq); i++) {
		radiant_profile_rd_hrrd_on_page4(&d, seq[i], i * 1000u, &act);
		zassert_true(act.kind == RADIANT_PROFILE_RD_HRRD_NONE ||
			     act.kind == RADIANT_PROFILE_RD_HRRD_OPEN_RD_SLAVE ||
			     act.kind == RADIANT_PROFILE_RD_HRRD_CLOSE_RD_SLAVE,
			     "passive emitted %d", act.kind);
		radiant_profile_rd_hrrd_tick(&d, i * 1000u + 500u, &act);
		zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_NONE);
	}
	/* Even a reply naming our id does not make a passive display lead. */
	hrrd_init(&d, true);
	radiant_profile_rd_hrrd_on_page4(&d, 2u, 0u, &act);
	open_cmd(reply, LEADER, RADIANT_PROFILE_RD_RF_2439);
	radiant_profile_rd_hrrd_on_open_cmd_reply(&d, reply);
	zassert_equal(d.state, RADIANT_PROFILE_RD_HRRD_FOLLOW);
}

ZTEST(radiant_profile_rd_session, test_hrrd_not_an_rd_strap)
{
	struct radiant_profile_rd_hrrd d;
	struct radiant_profile_rd_hrrd_action act;

	hrrd_init(&d, false);
	/* 0xFF and manufacturer data: never request. */
	radiant_profile_rd_hrrd_on_page4(&d, 0xFFu, 0u, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_NONE);
	radiant_profile_rd_hrrd_on_page4(&d, 0x37u, 0u, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_NONE);
	zassert_equal(d.state, RADIANT_PROFILE_RD_HRRD_NOT_RD);
}

ZTEST(radiant_profile_rd_session, test_hrrd_frequency_change_reopens)
{
	struct radiant_profile_rd_hrrd d;
	struct radiant_profile_rd_hrrd_action act;

	hrrd_init(&d, true);
	radiant_profile_rd_hrrd_on_page4(&d, 2u, 0u, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_OPEN_RD_SLAVE);
	radiant_profile_rd_hrrd_on_page4(&d, 3u, 250u, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_CLOSE_RD_SLAVE);
	radiant_profile_rd_hrrd_on_page4(&d, 3u, 500u, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_OPEN_RD_SLAVE);
	zassert_equal(act.rf_freq, 75u);
	/* The slave timing out by itself reopens on the next page 4. */
	radiant_profile_rd_hrrd_on_rd_closed(&d);
	radiant_profile_rd_hrrd_on_page4(&d, 3u, 750u, &act);
	zassert_equal(act.kind, RADIANT_PROFILE_RD_HRRD_OPEN_RD_SLAVE);
}

/* ── The pod display ────────────────────────────────────────────────────── */

static void pod_page(uint8_t page, bool bidir, uint16_t leader, uint8_t *body)
{
	struct radiant_profile_rd_metrics m;

	memset(&m, 0, sizeof(m));
	if (page == RADIANT_PROFILE_RD_PAGE_A) {
		zassert_equal(radiant_profile_rd_encode_a(&m, bidir, body), 0);
	} else {
		zassert_equal(radiant_profile_rd_encode_b(&m, leader, body), 0);
	}
}

ZTEST(radiant_profile_rd_session, test_pod_claims_then_pings_every_other)
{
	struct radiant_profile_rd_pod d;
	struct radiant_profile_rd_pod_action act;
	struct radiant_profile_rd pod;
	struct radiant_profile_rd_cfg cfg;
	uint8_t body[8];
	int speeds = 0;
	int requests = 0;

	memset(&cfg, 0, sizeof(cfg));
	cfg.bidirectional = true;
	zassert_equal(radiant_profile_rd_init(&pod, &cfg), 0);
	zassert_equal(radiant_profile_rd_pod_init(&d, true, 0x1234u), 0);

	for (int i = 0; i < 40; i++) {
		(void)radiant_profile_rd_next(&pod, body);
		radiant_profile_rd_pod_on_page(&d, body, &act);
		if (act.kind == RADIANT_PROFILE_RD_POD_SEND_LEADER_REQUEST) {
			uint16_t id;

			requests++;
			zassert_equal(radiant_profile_rd_decode_leader_request(act.body, &id), 0);
			zassert_equal(radiant_profile_rd_claim_leader(&pod, id, 0u), 0);
			radiant_profile_rd_pod_on_ack_result(&d, true);
		} else if (act.kind == RADIANT_PROFILE_RD_POD_SEND_SPEED) {
			speeds++;
		}
	}
	zassert_equal(requests, 1);
	zassert_true(d.leader);
	/* About half the messages after leadership: SD_RD_004. */
	zassert_within(speeds, 18, 2);
}

ZTEST(radiant_profile_rd_session, test_pod_respects_bidir_and_other_leader)
{
	struct radiant_profile_rd_pod d;
	struct radiant_profile_rd_pod_action act;
	uint8_t body[8];

	/* SD_RD_001: no bidirectional flag, no message. */
	zassert_equal(radiant_profile_rd_pod_init(&d, true, 0x1234u), 0);
	for (int i = 0; i < 10; i++) {
		pod_page((i & 1) ? RADIANT_PROFILE_RD_PAGE_B : RADIANT_PROFILE_RD_PAGE_A, false,
			 RADIANT_PROFILE_RD_LEADER_NONE, body);
		radiant_profile_rd_pod_on_page(&d, body, &act);
		zassert_equal(act.kind, RADIANT_PROFILE_RD_POD_NONE);
	}

	/* Another display leads: receive only. */
	zassert_equal(radiant_profile_rd_pod_init(&d, true, 0x1234u), 0);
	for (int i = 0; i < 10; i++) {
		pod_page((i & 1) ? RADIANT_PROFILE_RD_PAGE_B : RADIANT_PROFILE_RD_PAGE_A, true,
			 0x0999u, body);
		radiant_profile_rd_pod_on_page(&d, body, &act);
		zassert_equal(act.kind, RADIANT_PROFILE_RD_POD_NONE);
	}

	/* Receive-only display (passive): nothing even when free. */
	zassert_equal(radiant_profile_rd_pod_init(&d, false, 0u), 0);
	for (int i = 0; i < 10; i++) {
		pod_page((i & 1) ? RADIANT_PROFILE_RD_PAGE_B : RADIANT_PROFILE_RD_PAGE_A, true,
			 RADIANT_PROFILE_RD_LEADER_NONE, body);
		radiant_profile_rd_pod_on_page(&d, body, &act);
		zassert_equal(act.kind, RADIANT_PROFILE_RD_POD_NONE);
	}
	zassert_equal(radiant_profile_rd_pod_init(&d, true, 0u), -EINVAL);
}

ZTEST(radiant_profile_rd_session, test_pod_request_attempts_are_bounded)
{
	struct radiant_profile_rd_pod d;
	struct radiant_profile_rd_pod_action act;
	uint8_t body[8];
	int requests = 0;

	zassert_equal(radiant_profile_rd_pod_init(&d, true, 0x1234u), 0);
	for (int i = 0; i < 200; i++) {
		pod_page((i & 1) ? RADIANT_PROFILE_RD_PAGE_B : RADIANT_PROFILE_RD_PAGE_A, true,
			 RADIANT_PROFILE_RD_LEADER_NONE, body);
		radiant_profile_rd_pod_on_page(&d, body, &act);
		if (act.kind == RADIANT_PROFILE_RD_POD_SEND_LEADER_REQUEST) {
			requests++;
			radiant_profile_rd_pod_on_ack_result(&d, (i & 2) != 0);
		}
	}
	zassert_equal(requests, RADIANT_PROFILE_RD_LEADER_REQ_TRIES);
}

ZTEST(radiant_profile_rd_session, test_pod_asks_again_after_losing_leadership)
{
	struct radiant_profile_rd_pod d;
	struct radiant_profile_rd_pod_action act;
	uint8_t body[8];
	int requests = 0;

	zassert_equal(radiant_profile_rd_pod_init(&d, true, 0x1234u), 0);
	/* Two unacknowledged tries, then the pod names us. */
	for (int i = 0; i < 40 && !d.leader; i++) {
		pod_page((i & 1) ? RADIANT_PROFILE_RD_PAGE_B : RADIANT_PROFILE_RD_PAGE_A, true,
			 (requests >= 3) ? 0x1234u : RADIANT_PROFILE_RD_LEADER_NONE, body);
		radiant_profile_rd_pod_on_page(&d, body, &act);
		if (act.kind == RADIANT_PROFILE_RD_POD_SEND_LEADER_REQUEST) {
			requests++;
			radiant_profile_rd_pod_on_ack_result(&d, requests == 3);
		}
	}
	zassert_true(d.leader);

	/* The pod releases us (leader timeout): a fresh budget. */
	requests = 0;
	for (int i = 0; i < 200; i++) {
		pod_page((i & 1) ? RADIANT_PROFILE_RD_PAGE_B : RADIANT_PROFILE_RD_PAGE_A, true,
			 RADIANT_PROFILE_RD_LEADER_NONE, body);
		radiant_profile_rd_pod_on_page(&d, body, &act);
		if (act.kind == RADIANT_PROFILE_RD_POD_SEND_LEADER_REQUEST) {
			requests++;
			radiant_profile_rd_pod_on_ack_result(&d, false);
		}
	}
	zassert_equal(requests, RADIANT_PROFILE_RD_LEADER_REQ_TRIES);
}

/* ── The passive hunt ─────────────────────────────────────────────────── */

ZTEST(radiant_profile_rd_session, test_hunt_steps_then_pauses)
{
	struct radiant_profile_rd_hunt h;
	static const uint8_t order[4] = {3u, 39u, 61u, 75u};
	uint32_t t = 0u;

	radiant_profile_rd_hunt_init(&h);
	for (int i = 0; i < 4; i++) {
		zassert_equal(radiant_profile_rd_hunt_tick(&h, t), order[i]);
		zassert_equal(radiant_profile_rd_hunt_tick(&h, t + RADIANT_PROFILE_RD_HUNT_DWELL_MS - 1u),
			      order[i]);
		t += RADIANT_PROFILE_RD_HUNT_DWELL_MS;
	}
	/* All four unheard: closed for the pause, then a new sweep. */
	zassert_equal(radiant_profile_rd_hunt_tick(&h, t), 0u);
	zassert_equal(radiant_profile_rd_hunt_tick(&h, t + RADIANT_PROFILE_RD_HUNT_PAUSE_MS - 1u), 0u);
	zassert_equal(radiant_profile_rd_hunt_tick(&h, t + RADIANT_PROFILE_RD_HUNT_PAUSE_MS), 3u);
}

ZTEST(radiant_profile_rd_session, test_hunt_stays_while_heard)
{
	struct radiant_profile_rd_hunt h;
	uint32_t t;

	radiant_profile_rd_hunt_init(&h);
	zassert_equal(radiant_profile_rd_hunt_tick(&h, 0u), 3u);
	zassert_equal(radiant_profile_rd_hunt_tick(&h, 2500u), 39u);
	for (t = 3000u; t < 60000u; t += 500u) {
		radiant_profile_rd_hunt_on_heard(&h, t);
		zassert_equal(radiant_profile_rd_hunt_tick(&h, t), 39u);
	}
	/* Silent from the last heard: stays until LOST_MS, then moves on. */
	t -= 500u;
	zassert_equal(radiant_profile_rd_hunt_tick(&h, t + RADIANT_PROFILE_RD_HUNT_LOST_MS - 1u),
		      39u);
	zassert_equal(radiant_profile_rd_hunt_tick(&h, t + RADIANT_PROFILE_RD_HUNT_LOST_MS), 61u);
}

ZTEST(radiant_profile_rd_session, test_hunt_byte1_wins_and_not_rd_closes)
{
	struct radiant_profile_rd_hunt h;

	radiant_profile_rd_hunt_init(&h);
	(void)radiant_profile_rd_hunt_tick(&h, 0u);
	radiant_profile_rd_hunt_on_byte1(&h, RADIANT_PROFILE_RD_RF_ENUM_2461);
	zassert_equal(radiant_profile_rd_hunt_tick(&h, 100u), 61u);
	zassert_equal(radiant_profile_rd_hunt_tick(&h, 100000u), 61u); /* even unheard */
	/* Byte [1] back to 0: hunting again. */
	radiant_profile_rd_hunt_on_byte1(&h, 0u);
	zassert_equal(radiant_profile_rd_hunt_tick(&h, 200000u), 39u); /* index resumes */
	/* 0xFF: not an RD strap, never listen. */
	radiant_profile_rd_hunt_on_byte1(&h, 0xFFu);
	zassert_equal(radiant_profile_rd_hunt_tick(&h, 200100u), 0u);
	zassert_equal(radiant_profile_rd_hunt_tick(&h, 900000u), 0u);
}

ZTEST_SUITE(radiant_profile_rd_session, NULL, NULL, NULL, NULL, NULL);
