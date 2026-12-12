/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_light_master.c - the ANT+ Bike Lights light side
 * (radiant_light_master). The Edge frames are the ones test_profile_light.c
 * carries from the 2026-11-25 c2/c3 sessions (git b74d1f28): a RearVue 820
 * network, main light 25738, broadcast tt 0x75, controller id 4.
 */

#include <zephyr/ztest.h>

#include <errno.h>
#include <string.h>

#include <radiant/radiant_light_master.h>

static const uint8_t edge_connect_main[8] = {0x21, 0x01, 0x01, 0x04, 0x58, 0x8A, 0x64, 0x76};
static const uint8_t edge_connect_sec[8] = {0x21, 0x02, 0xFF, 0x04, 0x58, 0x8A, 0x64, 0x76};
/* Low beam + mode 4 to light 1, the same to light 2, beam off to all. */
static const uint8_t edge_set_1[8] = {0x22, 0x01, 0x28, 0x80, 0x04, 0x10, 0x12, 0xFF};
static const uint8_t edge_set_2[8] = {0x22, 0x02, 0x28, 0x81, 0x04, 0x10, 0x12, 0xFF};
static const uint8_t edge_off_all[8] = {0x22, 0x00, 0xF8, 0x84, 0x04, 0x10, 0x01, 0xFF};

static struct radiant_light_master lm;
static struct radiant_light_master lm2;
static unsigned int applied;
static uint8_t applied_mode;

static void on_apply(void *ctx, uint8_t mode, bool high_beam, uint8_t intensity)
{
	(void)ctx;
	(void)high_beam;
	(void)intensity;
	applied++;
	applied_mode = mode;
}

static struct radiant_light_master_cfg tail_cfg(void)
{
	struct radiant_light_master_cfg c;

	memset(&c, 0, sizeof(c));
	c.light_type = RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT;
	c.std_modes = RADIANT_PROFILE_LIGHT_MODE_BIT(1) | RADIANT_PROFILE_LIGHT_MODE_BIT(4) |
		      RADIANT_PROFILE_LIGHT_MODE_BIT(6) | RADIANT_PROFILE_LIGHT_MODE_BIT(7) |
		      RADIANT_PROFILE_LIGHT_MODE_BIT(10);
	c.beacon_modes = true;
	c.battery_capacity = 0xFFu;
	c.battery = RADIANT_PROFILE_LIGHT_BATTERY_GOOD;
	c.intensity_capable = true;
	c.id.manufacturer_id = 255u;
	c.id.model_number = 1u;
	c.id.sw_revision_supplemental = 0xFFu;
	c.id.serial_number = 0x12345678u;
	c.device_number = 25738u;
	c.trans_type = 0x75u;
	c.apply = on_apply;
	return c;
}

static void init_tail(struct radiant_light_master *m)
{
	struct radiant_light_master_cfg c = tail_cfg();

	applied = 0u;
	zassert_equal(radiant_light_master_init(m, &c), 0);
}

static uint8_t next_page(struct radiant_light_master *m, uint8_t *body)
{
	radiant_light_master_next(m, body);
	return body[0];
}

ZTEST(radiant_light_master, test_init_refuses_bad_config)
{
	struct radiant_light_master_cfg c = tail_cfg();

	c.light_type = 1u; /* Table 7-5 reserved */
	zassert_equal(radiant_light_master_init(&lm, &c), -EINVAL);
	c = tail_cfg();
	c.initial_mode = RADIANT_PROFILE_LIGHT_MODE_HAZARD; /* not supported */
	zassert_equal(radiant_light_master_init(&lm, &c), -EINVAL);
	c = tail_cfg();
	c.n_custom = RADIANT_LIGHT_MAX_CUSTOM + 1u;
	zassert_equal(radiant_light_master_init(&lm, &c), -EINVAL);
	c = tail_cfg();
	c.n_custom = 1u; /* a defined pattern with no lit segment */
	c.custom[0].pattern = RADIANT_PROFILE_LIGHT_PATTERN_DEFINED;
	c.custom[0].segment_10ms = 10u;
	zassert_equal(radiant_light_master_init(&lm, &c), -EINVAL);
	c.custom[0].seg[0] = RADIANT_PROFILE_LIGHT_LEVEL_HIGH;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	zassert_equal(lm.cfg.custom[0].mode, 61u, "custom modes count down from 61 "
		      "below the Beacon pair");
	c = tail_cfg();
	c.battery = 0u; /* Table 7-6 reserved */
	zassert_equal(radiant_light_master_init(&lm, &c), -EINVAL);
	c.battery = 8u;
	zassert_equal(radiant_light_master_init(&lm, &c), -EINVAL);
	c = tail_cfg();
	c.beacon_level = RADIANT_PROFILE_LIGHT_LEVEL_HIGH + 1u;
	zassert_equal(radiant_light_master_init(&lm, &c), -EINVAL);
	c = tail_cfg();
	c.device_number = 0u;
	zassert_equal(radiant_light_master_init(&lm, &c), -EINVAL);
	c = tail_cfg();
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	radiant_light_master_set_battery(&lm, 0u);
	zassert_equal(lm.battery, RADIANT_PROFILE_LIGHT_BATTERY_GOOD, "level 0 ignored");
	radiant_light_master_set_battery(&lm, 4u);
	zassert_equal(lm.battery, 4u);
}

/* 7.3.2: an unconnected light repeats 1, 2, 80, 81 with index 0. */
ZTEST(radiant_light_master, test_unconnected_pattern)
{
	static const uint8_t want[] = {1, 2, 80, 81, 1, 2, 80, 81, 1, 2, 80, 81};
	struct radiant_profile_light_state s;
	struct radiant_profile_light_caps c;
	uint8_t body[8];

	init_tail(&lm);
	for (size_t i = 0; i < ARRAY_SIZE(want); i++) {
		zassert_equal(next_page(&lm, body), want[i], "message %zu", i);
		if (body[0] == 1u) {
			zassert_equal(radiant_profile_light_decode_state(body, &s), 0);
			zassert_equal(s.light_index, 0u);
			zassert_equal(s.seq, RADIANT_PROFILE_LIGHT_SEQ_UNINIT);
		}
		if (body[0] == 2u) {
			zassert_equal(radiant_profile_light_decode_caps(body, &c), 0);
			zassert_equal(c.n_modes, 7u, "five standard + Beacon pair");
		}
	}
	zassert_equal(radiant_light_master_action(&lm, NULL), RADIANT_LIGHT_ACT_NONE);
}

/* The Edge's Connect for a main light with one secondary: index 1, the
 * shared master opened with the shared tt, page 1 three times, steady. */
ZTEST(radiant_light_master, test_edge_connect_makes_a_main_light)
{
	struct radiant_light_action_args a;
	struct radiant_profile_light_state s;
	uint8_t body[8];

	init_tail(&lm);
	zassert_equal(radiant_light_master_rx(&lm, edge_connect_main), 0);
	zassert_equal(lm.role, RADIANT_LIGHT_MAIN);
	zassert_equal(radiant_light_master_action(&lm, &a),
		      RADIANT_LIGHT_ACT_OPEN_SHARED_MASTER);
	zassert_equal(a.device_number, 25738u);
	zassert_equal(a.trans_type, 0x76u, "Table 7-37: upper nibble kept, low 6");
	zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_NONE,
		      "the action is read once");
	for (int i = 0; i < 3; i++) {
		zassert_equal(next_page(&lm, body), 1u, "event repeat %d", i);
		zassert_equal(radiant_profile_light_decode_state(body, &s), 0);
		zassert_equal(s.light_index, 1u);
		zassert_equal(s.seq, 4u, "7.4.7: page 1 echoes the controller id");
		zassert_equal(s.mode, RADIANT_PROFILE_LIGHT_MODE_STEADY_100,
			      "Connect state 3 is steady");
	}
	zassert_equal(applied, 1u);
}

/* The Edge's Connect for light 2: a secondary that opens a shared slave to
 * the main light and answers there under its index. */
ZTEST(radiant_light_master, test_edge_connect_makes_a_secondary)
{
	struct radiant_light_action_args a;
	uint8_t body[8];
	bool    acked;

	init_tail(&lm);
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), -EAGAIN,
		      "an unconnected light has no shared channel");
	zassert_equal(radiant_light_master_rx(&lm, edge_connect_sec), 0);
	zassert_equal(lm.role, RADIANT_LIGHT_SECONDARY);
	zassert_equal(radiant_light_master_action(&lm, &a),
		      RADIANT_LIGHT_ACT_OPEN_SHARED_SLAVE);
	zassert_equal(a.device_number, 25738u);
	zassert_equal(a.trans_type, 0x76u);
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	zassert_equal(body[0], 2u, "shared layout: byte 0 is its address");
	zassert_equal(body[1], RADIANT_PROFILE_LIGHT_PAGE_STATE);
	zassert_false(acked);
}

/* 7.17.1: a connected light keeps its index and ignores 0xFF. */
ZTEST(radiant_light_master, test_connected_light_keeps_its_index)
{
	uint8_t c[8];

	init_tail(&lm);
	zassert_equal(radiant_light_master_rx(&lm, edge_connect_main), 0);
	memcpy(c, edge_connect_sec, 8u);
	c[1] = 3u; /* not one of its secondaries */
	zassert_equal(radiant_light_master_rx(&lm, c), -ENOTSUP);
	memcpy(c, edge_connect_main, 8u);
	c[1] = 0xFFu;
	zassert_equal(radiant_light_master_rx(&lm, c), -ENOTSUP);
	zassert_equal(lm.index, 1u);
	/* A secondary Connect without the main light's channel is refused. */
	init_tail(&lm2);
	memcpy(c, edge_connect_sec, 8u);
	c[5] = 0u;
	c[6] = 0u;
	zassert_not_equal(radiant_light_master_rx(&lm2, c), 0);
	zassert_equal(lm2.role, RADIANT_LIGHT_UNCONNECTED);
}

/* The Edge's Light Settings through a main light: its own (applied, seq in
 * page 1), the secondary's (forwarded acknowledged on the shared channel,
 * seq still in the main's page 1, 5.4.1), then off to every light. */
ZTEST(radiant_light_master, test_edge_settings_through_a_main_light)
{
	struct radiant_profile_light_state s;
	uint8_t body[8];
	bool    acked;

	init_tail(&lm);
	zassert_equal(radiant_light_master_rx(&lm, edge_connect_main), 0);
	zassert_equal(radiant_light_master_rx(&lm, edge_set_1), 0);
	zassert_equal(lm.mode, RADIANT_PROFILE_LIGHT_MODE_STEADY_40);
	zassert_false(lm.high_beam);
	zassert_equal(applied_mode, RADIANT_PROFILE_LIGHT_MODE_STEADY_40);
	zassert_equal(next_page(&lm, body), 1u);
	zassert_equal(radiant_profile_light_decode_state(body, &s), 0);
	zassert_equal(s.seq, 0x80u);

	zassert_equal(radiant_light_master_rx(&lm, edge_set_2), 0);
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	zassert_true(acked, "a command for one secondary goes acknowledged");
	zassert_equal(body[0], 2u);
	zassert_equal(body[1], RADIANT_PROFILE_LIGHT_PAGE_SETTINGS);
	zassert_equal(lm.seq, 0x81u);

	zassert_equal(radiant_light_master_rx(&lm, edge_off_all), 0);
	zassert_equal(lm.mode, 0u, "beam off turns the light off");
	for (int i = 0; i < 2; i++) {
		zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
		zassert_false(acked, "a command for every light is broadcast");
		zassert_equal(body[0], 0u, "address 0: every secondary");
		zassert_equal(body[1], RADIANT_PROFILE_LIGHT_PAGE_SETTINGS);
	}
	zassert_equal(lm.seq, 0x84u);
}

/* 7.18.9: an unsupported mode ignores the whole command, sequence too. */
ZTEST(radiant_light_master, test_unsupported_mode_is_ignored)
{
	uint8_t set[8];

	init_tail(&lm);
	memcpy(set, edge_set_1, 8u);
	set[1] = 0u;
	set[6] = (uint8_t)((RADIANT_PROFILE_LIGHT_MODE_HAZARD << 2) | 2u);
	zassert_equal(radiant_light_master_rx(&lm, set), -ENOTSUP);
	zassert_equal(lm.seq, RADIANT_PROFILE_LIGHT_SEQ_UNINIT);
	zassert_equal(lm.mode, 0u);
	/* Another light type is not applied, but is confirmed. */
	set[2] = (uint8_t)(RADIANT_PROFILE_LIGHT_TYPE_HEADLIGHT << 4);
	set[6] = (uint8_t)((RADIANT_PROFILE_LIGHT_MODE_STEADY_100 << 2) | 2u);
	zassert_equal(radiant_light_master_rx(&lm, set), 0);
	zassert_equal(lm.mode, 0u);
	zassert_equal(lm.seq, 0x80u);
}

/* 5.2.5: two minutes without a controller message. A main light with
 * secondaries disconnects them four times on the shared channel, then asks
 * for it to close. One message before the limit nothing happens. */
ZTEST(radiant_light_master, test_controller_timeout_boundary)
{
	struct radiant_light_action_args a;
	uint8_t body[8];
	bool    acked;

	init_tail(&lm);
	zassert_equal(radiant_light_master_rx(&lm, edge_connect_main), 0);
	(void)radiant_light_master_action(&lm, &a);
	for (uint32_t i = 0; i < RADIANT_LIGHT_CONTROLLER_TIMEOUT_MSGS; i++) {
		radiant_light_master_next(&lm, body);
	}
	zassert_equal(lm.role, RADIANT_LIGHT_MAIN, "not yet at the limit");
	radiant_light_master_next(&lm, body);
	zassert_equal(lm.role, RADIANT_LIGHT_UNCONNECTED);
	zassert_equal(body[0], 1u, "the change is an event");
	zassert_equal(body[1], 0u);
	for (int i = 0; i < 4; i++) {
		zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_NONE,
			      "closed before disconnect %d", i);
		zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
		zassert_equal(body[0], 0u);
		zassert_equal(body[1], RADIANT_PROFILE_LIGHT_PAGE_DISCONNECT);
	}
	zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_NONE,
		      "closed with the fourth still to go out");
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), -EAGAIN);
	zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_CLOSE_SHARED);
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), -EAGAIN);

	/* Any controller page, a keep-alive page 18 included, restarts it. */
	init_tail(&lm);
	zassert_equal(radiant_light_master_rx(&lm, edge_connect_main), 0);
	for (uint32_t i = 0; i < RADIANT_LIGHT_CONTROLLER_TIMEOUT_MSGS; i++) {
		radiant_light_master_next(&lm, body);
	}
	(void)radiant_profile_light_encode_main_id(25738u, 0x75u, body);
	zassert_equal(radiant_light_master_rx(&lm, body), 0);
	radiant_light_master_next(&lm, body);
	zassert_equal(lm.role, RADIANT_LIGHT_MAIN);
}

/* Page 70: page 5 for Beacon twice by default, then the rotation resumes;
 * a request naming another light index is not answered. */
ZTEST(radiant_light_master, test_request_for_the_beacon_description)
{
	struct radiant_profile_light_mode_desc d;
	uint8_t req[8];
	uint8_t body[8];

	init_tail(&lm);
	zassert_equal(radiant_profile_light_encode_request(0xFFu, 5u,
							   RADIANT_LIGHT_MODE_BEACON, 0x80u,
							   req), 0);
	zassert_equal(radiant_light_master_rx(&lm, req), 0);
	for (int i = 0; i < 2; i++) {
		zassert_equal(next_page(&lm, body), 5u);
		zassert_equal(radiant_profile_light_decode_mode(body, &d), 0);
		zassert_equal(d.mode, RADIANT_LIGHT_MODE_BEACON);
	}
	zassert_equal(next_page(&lm, body), 1u);
	zassert_equal(radiant_profile_light_encode_request(5u, 1u, 0xFFu, 0x02u, req), 0);
	zassert_equal(radiant_light_master_rx(&lm, req), -ENOTSUP);
	zassert_equal(radiant_profile_light_encode_request(0xFFu, 5u, 50u, 0x02u, req), 0);
	zassert_equal(radiant_light_master_rx(&lm, req), -ENOTSUP,
		      "page 5 for a mode the light lacks");
}

/* The Beacon pair, exactly as page 5 describes them: 100 ms segments, ten
 * of them, the pulse last (7.8.6.1); a headlight pulses at medium. */
ZTEST(radiant_light_master, test_beacon_descriptions)
{
	struct radiant_light_master_cfg c = tail_cfg();
	struct radiant_profile_light_mode_desc d;
	uint8_t body[8];

	init_tail(&lm);
	zassert_equal(radiant_light_master_mode_desc(&lm, RADIANT_LIGHT_MODE_BEACON, &d), 0);
	zassert_equal(d.pattern, RADIANT_PROFILE_LIGHT_PATTERN_DEFINED);
	zassert_equal(d.segment_10ms, 10u);
	zassert_equal(radiant_profile_light_mode_segments(&d), 10u);
	for (int i = 0; i < 9; i++) {
		zassert_equal(d.seg[i], RADIANT_PROFILE_LIGHT_LEVEL_OFF);
	}
	zassert_equal(d.seg[9], RADIANT_PROFILE_LIGHT_LEVEL_HIGH);
	zassert_equal(radiant_profile_light_encode_mode(&d, body), 0);

	zassert_equal(radiant_light_master_mode_desc(&lm, RADIANT_LIGHT_MODE_BEACON_STEADY,
						     &d), 0);
	zassert_equal(d.seg[0], RADIANT_PROFILE_LIGHT_LEVEL_LOW);
	zassert_equal(d.seg[9], RADIANT_PROFILE_LIGHT_LEVEL_HIGH);

	c.light_type = RADIANT_PROFILE_LIGHT_TYPE_HEADLIGHT;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	zassert_equal(radiant_light_master_mode_desc(&lm, RADIANT_LIGHT_MODE_BEACON, &d), 0);
	zassert_equal(d.seg[9], RADIANT_PROFILE_LIGHT_LEVEL_MED);

	c.beacon_modes = false;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	zassert_equal(radiant_light_master_mode_desc(&lm, RADIANT_LIGHT_MODE_BEACON, &d),
		      -ENOTSUP);
}

/* The pattern clock: slow flash is off for the first second and lit for
 * the second; Beacon is lit only for its last 100 ms. */
ZTEST(radiant_light_master, test_pattern_clock_levels)
{
	struct radiant_light_master_cfg c = tail_cfg();
	uint8_t seg;

	c.initial_mode = RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	zassert_equal(radiant_light_master_level(&lm, 0u, &seg),
		      RADIANT_PROFILE_LIGHT_LEVEL_OFF);
	zassert_equal(seg, 0u);
	zassert_equal(radiant_light_master_level(&lm, 999999u, NULL),
		      RADIANT_PROFILE_LIGHT_LEVEL_OFF);
	zassert_equal(radiant_light_master_level(&lm, 1000000u, &seg),
		      RADIANT_PROFILE_LIGHT_LEVEL_HIGH);
	zassert_equal(seg, 1u);
	zassert_equal(radiant_light_master_level(&lm, 2000000u, NULL),
		      RADIANT_PROFILE_LIGHT_LEVEL_OFF, "the pattern repeats");

	c.initial_mode = RADIANT_LIGHT_MODE_BEACON;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	zassert_equal(radiant_light_master_level(&lm, 899999u, NULL),
		      RADIANT_PROFILE_LIGHT_LEVEL_OFF);
	zassert_equal(radiant_light_master_level(&lm, 900000u, NULL),
		      RADIANT_PROFILE_LIGHT_LEVEL_HIGH);
	/* Eight ticks of 124.6 ms = 997.07 ms: still inside the pulse, and
	 * 3 ms later the next period starts dark. */
	for (int i = 0; i < 8; i++) {
		radiant_light_master_tick(&lm);
	}
	zassert_equal(radiant_light_master_level(&lm, 0u, NULL),
		      RADIANT_PROFILE_LIGHT_LEVEL_HIGH);
	zassert_equal(radiant_light_master_level(&lm, 3000u, NULL),
		      RADIANT_PROFILE_LIGHT_LEVEL_OFF);
	zassert_equal(radiant_light_master_level(&lm, 903000u, NULL),
		      RADIANT_PROFILE_LIGHT_LEVEL_HIGH);
}

/* The phase marker: a main light's marker carries how far into its pattern
 * it is, and a secondary that started at another moment lands on the
 * main's segment. A frame without the signature is no marker. */
ZTEST(radiant_light_master, test_phase_marker_aligns_a_secondary)
{
	struct radiant_light_action_args a;
	uint8_t set[8];
	uint8_t body[8];
	uint8_t mode;
	uint16_t since;
	bool    acked;
	int     marker_at = -1;

	init_tail(&lm);
	init_tail(&lm2);
	zassert_equal(radiant_light_master_rx(&lm, edge_connect_main), 0);
	zassert_equal(radiant_light_master_rx(&lm2, edge_connect_sec), 0);
	(void)radiant_light_master_action(&lm, &a);
	(void)radiant_light_master_action(&lm2, &a);
	memcpy(set, edge_off_all, 8u);
	set[6] = (uint8_t)((RADIANT_LIGHT_MODE_BEACON << 2) | 2u);
	zassert_equal(radiant_light_master_rx(&lm, set), 0);
	/* The secondary got the mode 3 ticks later than the main. */
	for (int i = 0; i < 3; i++) {
		radiant_light_master_tick(&lm);
	}
	zassert_equal(radiant_light_master_rx(&lm2, set), 0);
	zassert_not_equal(lm.tick - lm.pattern_start, lm2.tick - lm2.pattern_start,
			  "setup: the two lights should start out of phase");

	/* The header's order: the main builds a message, the secondary
	 * receives it, then both tick for that message. */
	for (int i = 0; i < 16 && marker_at < 0; i++) {
		zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
		if (radiant_light_phase_decode(body, &mode, &since) == 0) {
			marker_at = i;
			zassert_equal(mode, RADIANT_LIGHT_MODE_BEACON);
			zassert_equal(body[0], 0u, "address 0");
			zassert_equal(radiant_light_master_rx_shared(&lm2, body), 0);
		}
		radiant_light_master_tick(&lm);
		radiant_light_master_tick(&lm2);
	}
	zassert_true(marker_at >= 0, "no marker in 16 shared messages");
	zassert_equal(lm.tick - lm.pattern_start, lm2.tick - lm2.pattern_start,
		      "the secondary is not in phase with the main");
	for (uint32_t us = 0u; us < 1000000u; us += 50000u) {
		zassert_equal(radiant_light_master_level(&lm, us, NULL),
			      radiant_light_master_level(&lm2, us, NULL), "at %u us", us);
	}

	body[2] = 0x00u;
	zassert_equal(radiant_light_phase_decode(body, &mode, &since), -EINVAL);
	zassert_equal(radiant_light_phase_encode(64u, 0u, body), -EINVAL);
}

/* Table 5-1: a self-cancelling turn signal returns to the mode before it
 * after 4 s (33 ticks of 124.6 ms), not sooner. */
ZTEST(radiant_light_master, test_turn_signal_cancels_itself)
{
	struct radiant_light_master_cfg c = tail_cfg();
	uint8_t set[8];

	c.initial_mode = RADIANT_PROFILE_LIGHT_MODE_STEADY_100;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	memcpy(set, edge_off_all, 8u);
	set[6] = (uint8_t)((RADIANT_PROFILE_LIGHT_MODE_TURN_L_SELF << 2) | 2u);
	zassert_equal(radiant_light_master_rx(&lm, set), 0);
	for (int i = 0; i < 32; i++) {
		radiant_light_master_tick(&lm);
	}
	zassert_equal(lm.mode, RADIANT_PROFILE_LIGHT_MODE_TURN_L_SELF, "3.99 s");
	radiant_light_master_tick(&lm);
	zassert_equal(lm.mode, RADIANT_PROFILE_LIGHT_MODE_STEADY_100);
	zassert_equal(applied_mode, RADIANT_PROFILE_LIGHT_MODE_STEADY_100);
}

/* A main light polls its secondary with page 70 twice and relays the page 1
 * it answers on the broadcast channel, after its own 1, 2, 80, 81. */
ZTEST(radiant_light_master, test_main_polls_and_relays_a_secondary)
{
	struct radiant_light_action_args a;
	uint8_t body[8];
	uint8_t reply[8];
	bool    acked;
	bool    relayed = false;

	init_tail(&lm);
	init_tail(&lm2);
	zassert_equal(radiant_light_master_rx(&lm, edge_connect_main), 0);
	zassert_equal(radiant_light_master_rx(&lm2, edge_connect_sec), 0);
	(void)radiant_light_master_action(&lm, &a);
	(void)radiant_light_master_action(&lm2, &a);

	for (int i = 0; i < 2; i++) {
		zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
		zassert_equal(body[0], 2u, "poll %d addressed to light 2", i);
		zassert_equal(body[1], RADIANT_PROFILE_LIGHT_PAGE_REQUEST);
	}
	zassert_equal(radiant_light_master_next_shared(&lm2, reply, &acked), 0);
	zassert_equal(radiant_light_master_rx_shared(&lm, reply), 0);
	for (int i = 0; i < 3; i++) {
		(void)next_page(&lm, body); /* the Connect's page 1 event */
	}
	for (int i = 0; i < 10 && !relayed; i++) {
		if (next_page(&lm, body) == 1u && body[1] == 2u) {
			relayed = true;
			zassert_equal(i, 4, "relayed after 1, 2, 80, 81");
		}
	}
	zassert_true(relayed, "the secondary's page 1 was never relayed");
}

/* A secondary: a disconnect for every light on the shared channel, or the
 * shared channel's loss, makes it unconnected and closes the channel. */
ZTEST(radiant_light_master, test_secondary_leaves_the_network)
{
	struct radiant_light_action_args a;
	uint8_t body[8];

	init_tail(&lm);
	zassert_equal(radiant_light_master_rx(&lm, edge_connect_sec), 0);
	(void)radiant_light_master_action(&lm, &a);
	zassert_equal(radiant_profile_light_encode_disconnect(0u, 4u, body), 0);
	(void)radiant_profile_light_to_shared(body);
	zassert_equal(radiant_light_master_rx_shared(&lm, body), 0);
	zassert_equal(lm.role, RADIANT_LIGHT_UNCONNECTED);
	zassert_equal(lm.index, 0u);
	zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_CLOSE_SHARED);

	zassert_equal(radiant_light_master_rx(&lm, edge_connect_sec), 0);
	(void)radiant_light_master_action(&lm, &a);
	radiant_light_master_shared_lost(&lm);
	zassert_equal(lm.role, RADIANT_LIGHT_UNCONNECTED);
	zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_CLOSE_SHARED);
}

/* Settings bytes: page 34 to `index`, light type 2 (taillight). */
static void settings(uint8_t *b, uint8_t index, uint8_t sub, uint8_t byte5, uint8_t mode,
		     uint8_t adj)
{
	b[0] = RADIANT_PROFILE_LIGHT_PAGE_SETTINGS;
	b[1] = index;
	b[2] = (uint8_t)(0x20u | sub);
	b[3] = 0x90u;
	b[4] = 4u;
	b[5] = byte5;
	b[6] = (uint8_t)(mode << 2);
	b[7] = adj;
}

static void connect_main(struct radiant_light_master *m, uint8_t n)
{
	uint8_t c[8];

	memcpy(c, edge_connect_main, 8u);
	c[2] = n;
	zassert_equal(radiant_light_master_rx(m, c), 0);
}

/* 5.2.6.1: a later Connect with more secondaries grows the network (no
 * second open); fewer is refused. 7.17.1: a Connect for a known secondary
 * reaching the main is forwarded to it, acknowledged; an unknown one is
 * refused. 7.3.3.2: the first poll goes to the first secondary. */
ZTEST(radiant_light_master, test_main_network_grows_and_forwards_connect)
{
	struct radiant_light_action_args a;
	uint8_t c[8];
	uint8_t body[8];
	bool    acked;

	init_tail(&lm);
	connect_main(&lm, 1u);
	zassert_equal(radiant_light_master_action(&lm, &a),
		      RADIANT_LIGHT_ACT_OPEN_SHARED_MASTER);
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	zassert_equal(body[0], 2u, "first poll: light 2");
	zassert_false(acked);
	connect_main(&lm, 2u);
	zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_NONE);
	zassert_equal(lm.n_secondaries, 2u);
	zassert_equal(lm.sec[1].index, 3u);
	memcpy(c, edge_connect_main, 8u);
	zassert_equal(radiant_light_master_rx(&lm, c), -ENOTSUP, "shrink");
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	zassert_equal(body[0], 2u, "second poll of light 2");

	memcpy(c, edge_connect_sec, 8u);
	c[1] = 3u;
	zassert_equal(radiant_light_master_rx(&lm, c), 0);
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	zassert_true(acked);
	zassert_equal(body[0], 3u);
	zassert_equal(body[1], RADIANT_PROFILE_LIGHT_PAGE_CONNECT);
	c[1] = 5u;
	zassert_equal(radiant_light_master_rx(&lm, c), -ENOTSUP);
}

/* While the main still tells its secondaries to disconnect, a new Connect
 * is refused; once the shared channel closes it is taken. */
ZTEST(radiant_light_master, test_connect_waits_for_the_disconnect_window)
{
	struct radiant_light_action_args a;
	uint8_t body[8];
	bool    acked;

	init_tail(&lm);
	connect_main(&lm, 1u);
	(void)radiant_light_master_action(&lm, &a);
	zassert_equal(radiant_profile_light_encode_disconnect(0u, 4u, body), 0);
	zassert_equal(radiant_light_master_rx(&lm, body), 0);
	zassert_equal(radiant_light_master_rx(&lm, edge_connect_main), -ENOTSUP);
	for (int i = 0; i < RADIANT_LIGHT_DISCONNECT_REPEATS; i++) {
		zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	}
	zassert_equal(radiant_light_master_rx(&lm, edge_connect_main), -ENOTSUP,
		      "the last disconnect has not gone out");
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), -EAGAIN);
	zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_CLOSE_SHARED);
	zassert_equal(radiant_light_master_rx(&lm, edge_connect_main), 0);
	zassert_equal(radiant_light_master_action(&lm, &a),
		      RADIANT_LIGHT_ACT_OPEN_SHARED_MASTER);
}

/* 7.16.1: four Disconnects go out before the shared channel closes. The
 * frame next_shared returns goes out a period later (ANT's buffered model),
 * and the next call is that transmission's EVENT_TX: the close comes on the
 * call after the fourth, never with it - a close at once would drop the
 * fourth from the radio's buffer (radiant_channel.c closes a master with no
 * operation bound at once). */
ZTEST(radiant_light_master, test_close_waits_for_the_last_disconnect)
{
	struct radiant_light_action_args a;
	uint8_t body[8];
	bool    acked;

	init_tail(&lm);
	connect_main(&lm, 2u);
	(void)radiant_light_master_action(&lm, &a);
	zassert_equal(radiant_profile_light_encode_disconnect(0u, 4u, body), 0);
	zassert_equal(radiant_light_master_rx(&lm, body), 0);
	for (int i = 0; i < (int)RADIANT_LIGHT_DISCONNECT_REPEATS; i++) {
		zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
		zassert_false(acked);
		zassert_equal(body[0], 0u, "to every secondary");
		zassert_equal(body[1], RADIANT_PROFILE_LIGHT_PAGE_DISCONNECT);
		zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_NONE,
			      "close asked with disconnect %d still to go out", i + 1);
	}
	/* The fourth's EVENT_TX: nothing more to send, now close. */
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), -EAGAIN);
	zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_CLOSE_SHARED);
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), -EAGAIN);
	zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_NONE, "once");
}

/* 5.2.6.2: a disconnected secondary is no longer polled; with none left
 * the shared channel carries only the phase marker. */
ZTEST(radiant_light_master, test_disconnected_secondary_is_not_polled)
{
	struct radiant_light_action_args a;
	uint8_t body[8];
	uint8_t mode;
	uint16_t since;
	bool    acked;

	init_tail(&lm);
	connect_main(&lm, 2u);
	(void)radiant_light_master_action(&lm, &a);
	zassert_equal(radiant_profile_light_encode_disconnect(2u, 4u, body), 0);
	zassert_equal(radiant_light_master_rx(&lm, body), 0);
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	zassert_true(acked, "the disconnect is forwarded");
	zassert_equal(body[0], 2u);
	for (int i = 0; i < 24; i++) {
		zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
		if (body[1] == RADIANT_PROFILE_LIGHT_PAGE_REQUEST) {
			zassert_equal(body[0], 3u, "message %d polls light %u", i, body[0]);
		}
	}
	zassert_equal(radiant_profile_light_encode_disconnect(3u, 4u, body), 0);
	zassert_equal(radiant_light_master_rx(&lm, body), 0);
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	for (int i = 0; i < 12; i++) {
		zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
		zassert_equal(radiant_light_phase_decode(body, &mode, &since), 0,
			      "message %d is not the marker", i);
	}
}

/* A secondary that stops answering is relayed no longer after
 * RADIANT_LIGHT_MISSED_ROUNDS unanswered poll rounds; an answer brings it
 * back. */
ZTEST(radiant_light_master, test_silent_secondary_is_no_longer_relayed)
{
	struct radiant_light_action_args a;
	uint8_t body[8];
	uint8_t reply[8];
	bool    acked;
	int     polls = 0;

	init_tail(&lm);
	init_tail(&lm2);
	zassert_equal(radiant_light_master_rx(&lm, edge_connect_main), 0);
	zassert_equal(radiant_light_master_rx(&lm2, edge_connect_sec), 0);
	(void)radiant_light_master_action(&lm, &a);
	(void)radiant_light_master_action(&lm2, &a);
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	zassert_equal(radiant_light_master_next_shared(&lm2, reply, &acked), 0);
	zassert_equal(radiant_light_master_rx_shared(&lm, reply), 0);
	zassert_true(lm.sec[0].heard);
	/* Finish this round, then RADIANT_LIGHT_MISSED_ROUNDS more. */
	while (polls < 1 + 2 * (int)RADIANT_LIGHT_MISSED_ROUNDS) {
		zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
		polls += (body[1] == RADIANT_PROFILE_LIGHT_PAGE_REQUEST);
	}
	zassert_true(lm.sec[0].heard, "after %u silent rounds", RADIANT_LIGHT_MISSED_ROUNDS);
	do {
		zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	} while (body[1] != RADIANT_PROFILE_LIGHT_PAGE_REQUEST);
	zassert_false(lm.sec[0].heard);
	zassert_equal(radiant_light_master_rx_shared(&lm, reply), 0);
	zassert_true(lm.sec[0].heard);
}

/* Intensity: only an intensity-capable light takes an adjustment; a timed
 * mode returns to the earlier intensity; a command for one sub-light is
 * not applied by a light without sub-lights. */
ZTEST(radiant_light_master, test_intensity_and_sub_light_commands)
{
	struct radiant_light_master_cfg c = tail_cfg();
	uint8_t set[8];

	c.intensity_capable = false;
	c.initial_mode = RADIANT_PROFILE_LIGHT_MODE_STEADY_100;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	settings(set, 0u, 0u, 0x20u, 0u, 30u);
	zassert_equal(radiant_light_master_rx(&lm, set), 0);
	zassert_equal(lm.intensity, 100u, "not intensity capable");

	c = tail_cfg();
	c.initial_mode = RADIANT_PROFILE_LIGHT_MODE_STEADY_100;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	zassert_equal(radiant_light_master_rx(&lm, set), 0);
	zassert_equal(lm.intensity, 30u);
	settings(set, 0u, 0u, 0u, RADIANT_PROFILE_LIGHT_MODE_TURN_L_SELF, 0xFFu);
	zassert_equal(radiant_light_master_rx(&lm, set), 0);
	zassert_equal(lm.intensity, 100u);
	for (int i = 0; i < 33; i++) {
		radiant_light_master_tick(&lm);
	}
	zassert_equal(lm.mode, RADIANT_PROFILE_LIGHT_MODE_STEADY_100);
	zassert_equal(lm.intensity, 30u, "intensity before the turn signal");

	applied = 0u;
	settings(set, 0u, 1u, 0u, 4u, 0xFFu);
	zassert_equal(radiant_light_master_rx(&lm, set), 0);
	zassert_equal(applied, 0u, "sub-light 1 command applied");
	zassert_equal(lm.mode, RADIANT_PROFILE_LIGHT_MODE_STEADY_100);
	zassert_equal(lm.seq, 0x90u, "the command is still acknowledged");
	settings(set, 0u, 1u | 8u, 0u, 4u, 0xFFu);
	zassert_equal(radiant_light_master_rx(&lm, set), 0);
	zassert_equal(lm.mode, 4u, "all sub-lights");
}

ZTEST_SUITE(radiant_light_master, NULL, NULL, NULL, NULL, NULL);
