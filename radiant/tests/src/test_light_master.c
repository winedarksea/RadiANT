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
static struct radiant_light_master lm3;
static unsigned int applied;
static uint8_t applied_mode;
static uint8_t applied_intensity;

static void on_apply(void *ctx, uint8_t mode, bool high_beam, uint8_t intensity)
{
	(void)ctx;
	(void)high_beam;
	applied++;
	applied_mode = mode;
	applied_intensity = intensity;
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

static void connect_main(struct radiant_light_master *m, uint8_t n);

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

static uint8_t page1_battery(struct radiant_light_master *m)
{
	struct radiant_profile_light_state s;
	uint8_t body[8];

	for (size_t i = 0u; i < 8u; i++) {
		if (next_page(m, body) == 1u) {
			zassert_equal(radiant_profile_light_decode_state(body, &s), 0);
			return s.battery;
		}
	}
	zassert_unreachable("no page 1");
	return 0u;
}

/* A board without a battery reading: unknown, from the start and set again
 * after a level (port/light's lb_battery()). */
ZTEST(radiant_light_master, test_battery_unknown)
{
	struct radiant_light_master_cfg c = tail_cfg();

	c.battery = RADIANT_PROFILE_LIGHT_BATTERY_INVALID;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	zassert_equal(page1_battery(&lm), RADIANT_PROFILE_LIGHT_BATTERY_INVALID);
	radiant_light_master_set_battery(&lm, RADIANT_PROFILE_LIGHT_BATTERY_LOW);
	zassert_equal(page1_battery(&lm), RADIANT_PROFILE_LIGHT_BATTERY_LOW);
	radiant_light_master_set_battery(&lm, RADIANT_PROFILE_LIGHT_BATTERY_INVALID);
	zassert_equal(page1_battery(&lm), RADIANT_PROFILE_LIGHT_BATTERY_INVALID);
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

/* A tail light in mode 1, with flash modes or steady only. */
static void init_off_case(struct radiant_light_master *m, bool steady_only)
{
	struct radiant_light_master_cfg c = tail_cfg();

	if (steady_only) {
		c.std_modes = RADIANT_PROFILE_LIGHT_MODE_BIT(1);
		c.beacon_modes = false;
	}
	c.initial_mode = 1u;
	zassert_equal(radiant_light_master_init(m, &c), 0);
}

static void off_all(uint8_t *set, uint8_t mode)
{
	memcpy(set, edge_off_all, 8u);
	set[6] = (uint8_t)((mode << 2) | RADIANT_PROFILE_LIGHT_BEAM_OFF);
}

/* 7.18.9 with beam off too: a mode the light lacks ignores the command, mode 0
 * or a mode it has turns it off. */
ZTEST(radiant_light_master, test_beam_off_and_the_mode_number)
{
	static const struct {
		bool steady_only;
		uint8_t mode;
		bool has;
	} cases[] = {
		{false, RADIANT_PROFILE_LIGHT_MODE_HAZARD, false},
		{false, 0u, true},
		{false, 1u, true},
		{true, 6u, false},
		{true, 0u, true},
		{true, 1u, true},
	};
	uint8_t set[8];

	for (size_t i = 0u; i < ARRAY_SIZE(cases); i++) {
		init_off_case(&lm, cases[i].steady_only);
		off_all(set, cases[i].mode);
		zassert_equal(radiant_light_master_rx(&lm, set),
			      cases[i].has ? 0 : -ENOTSUP, "case %zu", i);
		zassert_equal(lm.mode, cases[i].has ? 0u : 1u, "case %zu", i);
		zassert_equal(lm.seq,
			      cases[i].has ? 0x84u : RADIANT_PROFILE_LIGHT_SEQ_UNINIT,
			      "case %zu", i);
	}
}

/* The same on a steady-only secondary, from a main that forwards it. */
ZTEST(radiant_light_master, test_beam_off_forwarded_to_a_steady_secondary)
{
	static const uint8_t modes[] = {6u, 0u, 1u};
	uint8_t set[8];
	uint8_t body[8];
	bool    acked;

	for (size_t i = 0u; i < ARRAY_SIZE(modes); i++) {
		bool has = modes[i] != 6u;
		uint8_t seq;

		init_tail(&lm2);
		zassert_equal(radiant_light_master_rx(&lm2, edge_connect_main), 0);
		init_off_case(&lm, true);
		zassert_equal(radiant_light_master_rx(&lm, edge_connect_sec), 0);
		seq = lm.seq;
		off_all(set, modes[i]);
		zassert_equal(radiant_light_master_rx(&lm2, set), 0);
		zassert_equal(radiant_light_master_next_shared(&lm2, body, &acked), 0);
		zassert_equal(radiant_light_master_rx_shared(&lm, body),
			      has ? 0 : -ENOTSUP, "mode %u", modes[i]);
		zassert_equal(lm.mode, has ? 0u : 1u, "mode %u", modes[i]);
		zassert_equal(lm.seq, has ? 0x84u : seq, "mode %u", modes[i]);
	}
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

/* The pattern clock: slow flash is off for the first half second and lit
 * for the next; Beacon is lit only for its last 100 ms. Each mode that
 * flashes does so once a period, 60-240 times a minute (the UK's range),
 * and its period divides the 2 s cycle, which the sync needs. */
ZTEST(radiant_light_master, test_pattern_clock_levels)
{
	static const uint8_t modes[] = {RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH,
					RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH,
					RADIANT_LIGHT_MODE_BEACON_STEADY,
					RADIANT_LIGHT_MODE_BEACON};
	struct radiant_light_master_cfg c = tail_cfg();
	uint8_t seg;

	c.initial_mode = RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	zassert_equal(radiant_light_master_level(&lm, 0u, &seg),
		      RADIANT_PROFILE_LIGHT_LEVEL_OFF);
	zassert_equal(seg, 0u);
	zassert_equal(radiant_light_master_level(&lm, 499999u, NULL),
		      RADIANT_PROFILE_LIGHT_LEVEL_OFF);
	zassert_equal(radiant_light_master_level(&lm, 500000u, &seg),
		      RADIANT_PROFILE_LIGHT_LEVEL_HIGH);
	zassert_equal(seg, 1u);
	zassert_equal(radiant_light_master_level(&lm, 1000000u, NULL),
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

	for (size_t i = 0u; i < ARRAY_SIZE(modes); i++) {
		struct radiant_profile_light_mode_desc d;
		uint32_t flashes = 0u;
		uint32_t period_ms;
		uint8_t n;

		zassert_equal(radiant_light_master_mode_desc(&lm, modes[i], &d), 0);
		n = radiant_profile_light_mode_segments(&d);
		for (uint8_t s = 0u; s < n; s++) {
			flashes += d.seg[s] > d.seg[(s + n - 1u) % n] ? 1u : 0u;
		}
		period_ms = d.segment_10ms * 10u * n;
		zassert_equal(flashes, 1u, "mode %u", modes[i]);
		zassert_true(period_ms >= 250u && period_ms <= 1000u, "mode %u: %u ms", modes[i],
			     period_ms);
		zassert_equal(2000u % period_ms, 0u, "mode %u: %u ms", modes[i], period_ms);
	}
}

/* A shared network in the header's order: the main's frame goes out; each
 * secondary counts that message, then takes the frame if it is addressed to
 * it or to every light; the main ticks on its EVENT_TX and builds the next. */
static uint8_t net_body[8];

static void net_open(struct radiant_light_master *main)
{
	bool acked;

	zassert_equal(radiant_light_master_next_shared(main, net_body, &acked), 0);
}

static void net_msg(struct radiant_light_master *main, struct radiant_light_master *const *secs,
		    size_t n)
{
	bool acked;

	for (size_t i = 0u; i < n; i++) {
		radiant_light_master_tick(secs[i]);
		if (net_body[0] == 0u || net_body[0] == secs[i]->index) {
			(void)radiant_light_master_rx_shared(secs[i], net_body);
		}
	}
	radiant_light_master_tick(main);
	zassert_equal(radiant_light_master_next_shared(main, net_body, &acked), 0);
}

static uint16_t net_count(const struct radiant_light_master *m)
{
	return (uint16_t)(m->tick - m->phase_origin);
}

static void join(struct radiant_light_master *m, uint8_t index)
{
	struct radiant_light_action_args a;
	uint8_t c[8];

	memcpy(c, edge_connect_sec, 8u);
	c[1] = index;
	zassert_equal(radiant_light_master_rx(m, c), 0);
	zassert_equal(radiant_light_master_action(m, &a), RADIANT_LIGHT_ACT_OPEN_SHARED_SLAVE);
}

/* A Light Settings with `mode` for `index` (0 every light). */
static void set_mode_cmd(struct radiant_light_master *m, uint8_t index, uint8_t mode)
{
	uint8_t set[8];

	memcpy(set, edge_off_all, 8u);
	set[1] = index;
	set[6] = (uint8_t)((mode << 2) | RADIANT_PROFILE_LIGHT_BEAM_KEEP);
	zassert_equal(radiant_light_master_rx(m, set), 0, "mode %u", mode);
}

/* The phase marker: a secondary that got its mode at another moment, and
 * counts on its own, lands on the main's network count and segment. A frame
 * without the signature is no marker. */
ZTEST(radiant_light_master, test_phase_marker_aligns_a_secondary)
{
	struct radiant_light_action_args a;
	struct radiant_light_master *secs[1] = {&lm2};
	struct radiant_light_phase ph;
	uint8_t body[8];
	bool    aligned = false;

	init_tail(&lm);
	init_tail(&lm2);
	connect_main(&lm, 1u);
	(void)radiant_light_master_action(&lm, &a);
	join(&lm2, 2u);
	set_mode_cmd(&lm, 1u, RADIANT_LIGHT_MODE_BEACON);
	/* The secondary got the mode 3 ticks later than the main, and has
	 * counted 5 more messages. */
	for (int i = 0; i < 3; i++) {
		radiant_light_master_tick(&lm);
	}
	for (int i = 0; i < 8; i++) {
		radiant_light_master_tick(&lm2);
	}
	set_mode_cmd(&lm2, 0u, RADIANT_LIGHT_MODE_BEACON);
	zassert_not_equal(net_count(&lm), net_count(&lm2), "setup: out of phase");

	net_open(&lm);
	for (int i = 0; i < 16 && !aligned; i++) {
		aligned = radiant_light_phase_decode(net_body, &ph) == 0;
		if (aligned) {
			zassert_equal(ph.mode, RADIANT_LIGHT_MODE_BEACON);
			zassert_false(ph.sync_off);
			zassert_equal(ph.sub, 0u);
			zassert_equal(net_body[0], 0u, "address 0");
		}
		net_msg(&lm, secs, 1u);
	}
	zassert_true(aligned, "no marker in 16 shared messages");
	zassert_equal(net_count(&lm), net_count(&lm2), "the secondary is not in phase");
	for (uint32_t us = 0u; us < 1000000u; us += 50000u) {
		zassert_equal(radiant_light_master_level(&lm, us, NULL),
			      radiant_light_master_level(&lm2, us, NULL), "at %u us", us);
	}

	memcpy(body, net_body, 8u);
	zassert_equal(radiant_light_phase_encode(&ph, body), 0);
	body[2] = 0x00u;
	zassert_equal(radiant_light_phase_decode(body, &ph), -EINVAL);
	ph.mode = 64u;
	zassert_equal(radiant_light_phase_encode(&ph, body), -EINVAL);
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

/* The Edge's own Connect for index 2 naming another main light (here the
 * bench's Varia, 1717, shared tt 0xE6), sent to a light it made a main with
 * no Disconnect first (bench, 2026-12-17): the light moves into that
 * network. The same from another controller keeps 7.17.1: the main stays. */
static const uint8_t edge_connect_varia[8] = {0x21, 0x02, 0xFF, 0x04, 0x58, 0xB5, 0x06, 0xE6};

ZTEST(radiant_light_master, test_own_controller_moves_main_into_another_network)
{
	struct radiant_light_action_args a;
	uint8_t c[8];

	init_tail(&lm);
	connect_main(&lm, 1u);
	zassert_equal(radiant_light_master_action(&lm, &a),
		      RADIANT_LIGHT_ACT_OPEN_SHARED_MASTER);

	memcpy(c, edge_connect_varia, 8u);
	c[3] = 9u; /* another rider's Edge: 7.17.1, forwarded to light 2 */
	zassert_equal(radiant_light_master_rx(&lm, c), 0);
	zassert_equal(lm.role, RADIANT_LIGHT_MAIN, "another controller cannot move it");
	zassert_equal(lm.index, 1u);

	zassert_equal(radiant_light_master_rx(&lm, edge_connect_varia), 0);
	zassert_equal(lm.role, RADIANT_LIGHT_SECONDARY);
	zassert_equal(lm.index, 2u);
	zassert_equal(radiant_light_master_action(&lm, &a),
		      RADIANT_LIGHT_ACT_OPEN_SHARED_SLAVE);
	zassert_equal(a.device_number, 1717u);
	zassert_equal(a.trans_type, 0xE6u);
}

/* A main whose secondary answered tells it to disconnect first (7.16.1) and
 * refuses the move for now; the Edge's next Connect joins. */
ZTEST(radiant_light_master, test_move_tells_secondaries_first)
{
	struct radiant_light_action_args a;
	uint8_t body[8];
	uint8_t reply[8];
	bool    acked;

	init_tail(&lm);
	init_tail(&lm2);
	connect_main(&lm, 1u);
	zassert_equal(radiant_light_master_rx(&lm2, edge_connect_sec), 0);
	(void)radiant_light_master_action(&lm, &a);
	(void)radiant_light_master_action(&lm2, &a);
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	zassert_equal(radiant_light_master_next_shared(&lm2, reply, &acked), 0);
	zassert_equal(radiant_light_master_rx_shared(&lm, reply), 0);

	zassert_equal(radiant_light_master_rx(&lm, edge_connect_varia), -EAGAIN);
	zassert_equal(lm.role, RADIANT_LIGHT_UNCONNECTED);
	for (int i = 0; i < RADIANT_LIGHT_DISCONNECT_REPEATS; i++) {
		zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
		zassert_equal(body[1], RADIANT_PROFILE_LIGHT_PAGE_DISCONNECT);
	}
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), -EAGAIN);
	zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_CLOSE_SHARED);
	zassert_equal(radiant_light_master_rx(&lm, edge_connect_varia), 0);
	zassert_equal(lm.role, RADIANT_LIGHT_SECONDARY);
	zassert_equal(radiant_light_master_action(&lm, &a),
		      RADIANT_LIGHT_ACT_OPEN_SHARED_SLAVE);
	zassert_equal(a.device_number, 1717u);
}

/* A secondary its controller puts under another main follows it there. */
ZTEST(radiant_light_master, test_own_controller_moves_secondary)
{
	struct radiant_light_action_args a;
	uint8_t c[8];

	init_tail(&lm);
	memcpy(c, edge_connect_varia, 8u);
	c[5] = 0x10u; /* main 0x0610 first */
	zassert_equal(radiant_light_master_rx(&lm, c), 0);
	zassert_equal(radiant_light_master_action(&lm, &a),
		      RADIANT_LIGHT_ACT_OPEN_SHARED_SLAVE);
	zassert_equal(radiant_light_master_rx(&lm, c), 0, "same network: applied, no move");
	zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_NONE);

	zassert_equal(radiant_light_master_rx(&lm, edge_connect_varia), 0);
	zassert_equal(lm.role, RADIANT_LIGHT_SECONDARY);
	zassert_equal(lm.main_device, 1717u);
	zassert_equal(radiant_light_master_action(&lm, &a),
		      RADIANT_LIGHT_ACT_OPEN_SHARED_SLAVE);
	zassert_equal(a.device_number, 1717u);
	zassert_equal(a.trans_type, 0xE6u);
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
	struct radiant_light_phase ph;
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
		zassert_equal(radiant_light_phase_decode(body, &ph), 0,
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

/* The 0xF8 layout: mode in bits 0-5, sync off in bit 7 (bit 6 ignored),
 * the count little-endian, the sub-message offset in byte 7. */
ZTEST(radiant_light_master, test_phase_marker_layout)
{
	static const uint8_t want[8] = {0x00, 0xF8, 0x52, 0x01, 0xBF, 0x34, 0x12, 0x80};
	struct radiant_light_phase p = {.mode = 63u, .sync_off = true, .net_count = 0x1234u,
					.sub = 0x80u};
	struct radiant_light_phase q;
	uint8_t body[8];

	zassert_equal(radiant_light_phase_encode(&p, body), 0);
	zassert_mem_equal(body, want, 8u);
	body[4] = 0x7Fu; /* bit 6 set: reserved, ignored */
	zassert_equal(radiant_light_phase_decode(body, &q), 0);
	zassert_equal(q.mode, 63u);
	zassert_false(q.sync_off);
	zassert_equal(q.net_count, 0x1234u);
	zassert_equal(q.sub, 0x80u);
	body[3] = 2u;
	zassert_equal(radiant_light_phase_decode(body, &q), -EINVAL, "version 2");
}

/* The marker carries the count of the message it goes out in: once the
 * main has ticked for that message, its own count is the marker's. */
ZTEST(radiant_light_master, test_marker_carries_its_own_message_count)
{
	struct radiant_light_action_args a;
	struct radiant_light_phase ph;
	int found = 0;

	init_tail(&lm);
	connect_main(&lm, 1u);
	(void)radiant_light_master_action(&lm, &a);
	for (int i = 0; i < 5; i++) {
		radiant_light_master_tick(&lm);
	}
	net_open(&lm);
	for (int i = 0; i < 40; i++) {
		bool marker = radiant_light_phase_decode(net_body, &ph) == 0;

		if (marker) {
			zassert_equal(ph.net_count, (uint16_t)(net_count(&lm) + 1u));
		}
		net_msg(&lm, NULL, 0u);
		if (marker) {
			zassert_equal(net_count(&lm), ph.net_count, "marker %d", found);
			found++;
		}
	}
	zassert_true(found >= 4, "%d markers in 40 messages", found);
}

static struct radiant_light_master_cfg head_cfg(void)
{
	struct radiant_light_master_cfg c = tail_cfg();

	c.light_type = RADIANT_PROFILE_LIGHT_TYPE_HEADLIGHT; /* Beacon MED */
	c.id.manufacturer_id = 1u;
	c.device_number = 4001u;
	return c;
}

static struct radiant_light_master_cfg dim_cfg(void)
{
	struct radiant_light_master_cfg c = tail_cfg();
	static const struct radiant_profile_light_mode_desc odd = {
		.pattern = RADIANT_PROFILE_LIGHT_PATTERN_DEFINED,
		.segment_10ms = 30u,
		.seg = {RADIANT_PROFILE_LIGHT_LEVEL_OFF, RADIANT_PROFILE_LIGHT_LEVEL_HIGH},
	};

	c.beacon_level = RADIANT_PROFILE_LIGHT_LEVEL_LOW;
	c.id.manufacturer_id = 70u;
	c.custom[0] = odd; /* mode 61, a 600 ms period */
	c.n_custom = 1u;
	c.intensity_capable = false;
	c.device_number = 4002u;
	return c;
}

/* A steady main with two secondaries in slow flash, told at different
 * messages: the two flash together; and the main, switched to slow flash
 * later, joins them without a marker. */
ZTEST(radiant_light_master, test_steady_main_keeps_flashing_secondaries_in_step)
{
	struct radiant_light_action_args a;
	struct radiant_light_master_cfg c = head_cfg();
	struct radiant_light_master *secs[2] = {&lm2, &lm3};

	c.initial_mode = RADIANT_PROFILE_LIGHT_MODE_STEADY_100;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	connect_main(&lm, 2u);
	(void)radiant_light_master_action(&lm, &a);
	init_tail(&lm2);
	c = dim_cfg();
	zassert_equal(radiant_light_master_init(&lm3, &c), 0);
	join(&lm2, 2u);
	join(&lm3, 3u);
	/* Each light has counted on its own before: only the marker can
	 * bring them to one count. */
	for (int i = 0; i < 5; i++) {
		radiant_light_master_tick(&lm2);
	}
	for (int i = 0; i < 11; i++) {
		radiant_light_master_tick(&lm3);
	}
	zassert_not_equal(net_count(&lm2), net_count(&lm3));
	net_open(&lm);
	for (int i = 0; i < 24; i++) {
		if (i == 2) {
			set_mode_cmd(&lm2, 0u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
		}
		if (i == 13) {
			set_mode_cmd(&lm3, 0u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
		}
		net_msg(&lm, secs, 2u);
	}
	zassert_equal(net_count(&lm2), net_count(&lm));
	zassert_equal(net_count(&lm3), net_count(&lm));
	set_mode_cmd(&lm, 1u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	for (int k = 0; k < 20; k++) {
		for (uint32_t us = 0u; us < 124000u; us += 4000u) {
			uint8_t l1 = radiant_light_master_level(&lm, us, NULL);

			zassert_equal(radiant_light_master_level(&lm2, us, NULL), l1);
			zassert_equal(radiant_light_master_level(&lm3, us, NULL), l1);
		}
		net_msg(&lm, secs, 2u);
	}
}

/* Three makers (a taillight with a HIGH Beacon, a headlight whose Beacon is
 * MED, a light with a LOW Beacon and a custom mode): in every mode they
 * share, they are lit and dark at the same instants, from the network count
 * alone, whichever of them changed mode last. */
ZTEST(radiant_light_master, test_makers_share_edges_in_shared_modes)
{
	static const uint8_t shared[] = {RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH,
					 RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH,
					 RADIANT_LIGHT_MODE_BEACON};
	struct radiant_light_action_args a;
	struct radiant_light_master_cfg c = head_cfg();
	struct radiant_light_master *secs[2] = {&lm2, &lm3};

	init_tail(&lm);
	connect_main(&lm, 2u);
	(void)radiant_light_master_action(&lm, &a);
	zassert_equal(radiant_light_master_init(&lm2, &c), 0);
	c = dim_cfg();
	zassert_equal(radiant_light_master_init(&lm3, &c), 0);
	join(&lm2, 2u);
	join(&lm3, 3u);
	/* Each light has counted on its own before: only the marker can
	 * bring them to one count. */
	for (int i = 0; i < 5; i++) {
		radiant_light_master_tick(&lm2);
	}
	for (int i = 0; i < 11; i++) {
		radiant_light_master_tick(&lm3);
	}
	zassert_not_equal(net_count(&lm2), net_count(&lm3));
	net_open(&lm);
	for (size_t m = 0u; m < ARRAY_SIZE(shared); m++) {
		set_mode_cmd(&lm3, 0u, 61u); /* the odd one out first */
		for (int i = 0; i < 20; i++) {
			if (i == 1) {
				set_mode_cmd(&lm2, 0u, shared[m]);
			} else if (i == 6) {
				set_mode_cmd(&lm3, 0u, shared[m]);
			} else if (i == 11) {
				set_mode_cmd(&lm, 1u, shared[m]);
			}
			net_msg(&lm, secs, 2u);
		}
		for (int k = 0; k < 17; k++) {
			for (uint32_t us = 0u; us < 124000u; us += 2000u) {
				bool on = radiant_light_master_level(&lm, us, NULL) != 0u;

				zassert_equal(radiant_light_master_level(&lm2, us, NULL) != 0u, on,
					      "mode %u, message %d, %u us", shared[m], k, us);
				zassert_equal(radiant_light_master_level(&lm3, us, NULL) != 0u, on,
					      "mode %u, message %d, %u us", shared[m], k, us);
			}
			net_msg(&lm, secs, 2u);
		}
	}
}

/* Without the Beacon pair, modes 63 and 62 are the maker's own custom
 * modes, not the Beacon. */
ZTEST(radiant_light_master, test_custom_63_without_beacon_modes)
{
	struct radiant_light_master_cfg c = tail_cfg();
	struct radiant_profile_light_mode_desc d;
	static const struct radiant_profile_light_mode_desc odd = {
		.pattern = RADIANT_PROFILE_LIGHT_PATTERN_DEFINED,
		.segment_10ms = 30u,
		.seg = {RADIANT_PROFILE_LIGHT_LEVEL_OFF, RADIANT_PROFILE_LIGHT_LEVEL_OFF,
			RADIANT_PROFILE_LIGHT_LEVEL_HIGH},
	};

	c.beacon_modes = false;
	c.custom[0] = odd;
	c.n_custom = 1u;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	zassert_equal(radiant_light_master_mode_desc(&lm, 63u, &d), 0);
	zassert_equal(d.segment_10ms, 30u, "custom 63, not the Beacon");
	zassert_equal(radiant_profile_light_mode_segments(&d), 3u);
	zassert_equal(radiant_light_master_mode_desc(&lm, 62u, &d), -ENOTSUP);
	lm.mode = 63u;
	zassert_equal(radiant_light_master_level(&lm, 610000u, NULL),
		      RADIANT_PROFILE_LIGHT_LEVEL_HIGH, "the 900 ms pattern's lit third");
}

/* A standalone light restarts its pattern at a mode change; a light in a
 * network keeps the network's phase. */
ZTEST(radiant_light_master, test_mode_change_keeps_the_network_phase)
{
	struct radiant_light_action_args a;

	init_tail(&lm);
	for (int i = 0; i < 3; i++) {
		radiant_light_master_tick(&lm);
	}
	set_mode_cmd(&lm, 0u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	zassert_equal(net_count(&lm), 0u, "standalone: the pattern starts now");
	zassert_equal(radiant_light_master_level(&lm, 0u, NULL), RADIANT_PROFILE_LIGHT_LEVEL_OFF);

	init_tail(&lm);
	connect_main(&lm, 1u);
	(void)radiant_light_master_action(&lm, &a);
	for (int i = 0; i < 3; i++) {
		radiant_light_master_tick(&lm);
	}
	set_mode_cmd(&lm, 1u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	zassert_equal(net_count(&lm), 3u, "in a network: the phase runs on");
	zassert_equal(lm.mode_start, 3u);

	/* A controller's main with no secondaries is a light on its own. */
	init_tail(&lm);
	connect_main(&lm, 0u);
	for (int i = 0; i < 3; i++) {
		radiant_light_master_tick(&lm);
	}
	set_mode_cmd(&lm, 1u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	zassert_equal(net_count(&lm), 0u, "a main alone: the pattern starts now");
}

/* Table 5-1's 4 s for a self-cancelling turn signal runs from its mode
 * change, not from the network's phase origin. */
ZTEST(radiant_light_master, test_turn_signal_cancels_four_seconds_after_its_change)
{
	struct radiant_light_action_args a;

	init_tail(&lm);
	connect_main(&lm, 1u);
	(void)radiant_light_master_action(&lm, &a);
	set_mode_cmd(&lm, 1u, RADIANT_PROFILE_LIGHT_MODE_STEADY_100);
	for (int i = 0; i < 100; i++) {
		radiant_light_master_tick(&lm);
	}
	set_mode_cmd(&lm, 1u, RADIANT_PROFILE_LIGHT_MODE_TURN_L_SELF);
	for (int i = 0; i < 32; i++) {
		radiant_light_master_tick(&lm);
	}
	zassert_equal(lm.mode, RADIANT_PROFILE_LIGHT_MODE_TURN_L_SELF, "3.99 s");
	radiant_light_master_tick(&lm);
	zassert_equal(lm.mode, RADIANT_PROFILE_LIGHT_MODE_STEADY_100);
	zassert_equal(net_count(&lm), 133u, "the phase is untouched");
}

/* Level of `mode` at `pos_us` into the pattern, from page 5 alone. */
static uint8_t ref_level(struct radiant_light_master *m, uint8_t mode, uint64_t pos_us)
{
	struct radiant_profile_light_mode_desc d;
	uint64_t seg_us;
	uint8_t n;

	zassert_equal(radiant_light_master_mode_desc(m, mode, &d), 0);
	n = radiant_profile_light_mode_segments(&d);
	seg_us = (uint64_t)d.segment_10ms * 10000u;
	return d.seg[(pos_us % (seg_us * n)) / seg_us];
}

/* The 16-bit count wraps at 65536 messages, 8168 s: a whole number of every
 * standard and Beacon period, so no pattern skips at the wrap. */
ZTEST(radiant_light_master, test_patterns_run_on_across_the_count_wrap)
{
	static const uint8_t modes[] = {RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH,
					RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH,
					RADIANT_PROFILE_LIGHT_MODE_TURN_L_SELF,
					RADIANT_LIGHT_MODE_BEACON,
					RADIANT_LIGHT_MODE_BEACON_STEADY};

	init_tail(&lm);
	for (size_t i = 0u; i < ARRAY_SIZE(modes); i++) {
		lm.mode = modes[i];
		for (uint32_t k = 65520u; k < 65560u; k++) {
			lm.tick = k + 0x01000000u;
			lm.phase_origin = 0x01000000u;
			for (uint32_t us = 1000u; us < 124000u; us += 10000u) {
				/* The unwrapped position: k * 4084 / 32768 s. */
				uint64_t pos = (uint64_t)k * 4084000000ull / 32768u + us;

				zassert_equal(radiant_light_master_level(&lm, us, NULL),
					      ref_level(&lm, modes[i], pos), "mode %u, message %u",
					      modes[i], k);
			}
		}
	}
}

/* The marker's byte 7 places the secondary a fraction of a message later:
 * 128/256 is half a message, about 62.3 ms on the pattern. */
ZTEST(radiant_light_master, test_marker_sub_offset_shifts_the_pattern)
{
	struct radiant_light_phase ph = {.mode = RADIANT_LIGHT_MODE_BEACON, .net_count = 7u};
	uint8_t body[8];
	uint32_t moved = 0u;

	init_tail(&lm);
	init_tail(&lm2);
	join(&lm, 2u);
	join(&lm2, 3u);
	set_mode_cmd(&lm, 0u, RADIANT_LIGHT_MODE_BEACON);
	set_mode_cmd(&lm2, 0u, RADIANT_LIGHT_MODE_BEACON);
	zassert_equal(radiant_light_phase_encode(&ph, body), 0);
	zassert_equal(radiant_light_master_rx_shared(&lm, body), 0);
	ph.sub = 128u;
	zassert_equal(radiant_light_phase_encode(&ph, body), 0);
	zassert_equal(radiant_light_master_rx_shared(&lm2, body), 0);
	zassert_equal(lm2.phase_cnt, 2042u, "half of 4084 counts");
	zassert_equal(net_count(&lm), net_count(&lm2));

	for (uint32_t us = 0u; us < 2000000u; us += 5000u) {
		/* 7 messages, then half of one: 7.5 * 4084 / 32768 s. */
		uint64_t pos = 7ull * 4084000000ull / 32768u + 4084000000ull / 65536u + us;
		uint8_t want = ref_level(&lm2, RADIANT_LIGHT_MODE_BEACON, pos);

		zassert_equal(radiant_light_master_level(&lm2, us, NULL), want, "at %u us", us);
		moved += radiant_light_master_level(&lm, us, NULL) != want;
	}
	zassert_true(moved > 0u, "byte 7 did not move the pattern");
}

/* A forwarded command takes the marker's slot: the marker goes out after
 * it, not a second later. */
ZTEST(radiant_light_master, test_forward_delays_the_marker_without_dropping_it)
{
	struct radiant_light_action_args a;
	struct radiant_light_phase ph;
	uint8_t body[8];
	bool acked;

	init_tail(&lm);
	connect_main(&lm, 1u);
	(void)radiant_light_master_action(&lm, &a);
	while (lm.sm != RADIANT_LIGHT_PHASE_EVERY - 1u) {
		zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	}
	set_mode_cmd(&lm, 0u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH); /* twice, broadcast */
	for (int i = 0; i < 2; i++) {
		zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
		zassert_equal(body[1], RADIANT_PROFILE_LIGHT_PAGE_SETTINGS, "forward %d", i);
	}
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	zassert_equal(radiant_light_phase_decode(body, &ph), 0, "the marker after them");
	zassert_false(acked);

	/* An acknowledged forward to one light, the same. */
	while (lm.sm % RADIANT_LIGHT_PHASE_EVERY != RADIANT_LIGHT_PHASE_EVERY - 1u) {
		zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	}
	set_mode_cmd(&lm, 2u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	zassert_true(acked);
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	zassert_equal(radiant_light_phase_decode(body, &ph), 0);
	zassert_equal(radiant_light_master_next_shared(&lm, body, &acked), 0);
	zassert_equal(body[1], RADIANT_PROFILE_LIGHT_PAGE_REQUEST, "then the polls go on");
}

/* ── Group sync (radiant_light_sync.h): the master's side ─────────────── */

#define MSG_US_T 124634u

static void init_group(struct radiant_light_master *m, uint8_t mode)
{
	struct radiant_light_master_cfg c = tail_cfg();

	c.group_sync = true;
	zassert_equal(radiant_light_master_init(m, &c), 0);
	if (mode != 0u) {
		set_mode_cmd(m, 0u, mode);
	}
}

static uint16_t f9_pos;
static bool f9_relay;

/* Messages until the next 0xF9 (or `max`); its pos and relay bit. */
static int next_f9(struct radiant_light_master *m, int max, uint8_t *b)
{
	struct radiant_light_group g;

	for (int i = 1; i <= max; i++) {
		radiant_light_master_tick(m);
		radiant_light_master_next_at(m, b, 1000u);
		if (b[0] == RADIANT_LIGHT_PAGE_GROUP) {
			zassert_equal(radiant_light_group_decode(b, &g), 0);
			f9_pos = g.pos;
			f9_relay = g.relay;
			return i;
		}
	}
	return -1;
}

/* 0xF9 goes out every 8th message with the light's own position at the
 * frame's TX, once the app has given it a domain; not without one, not in
 * mode 0, not when the light is built without group sync. */
ZTEST(radiant_light_master, test_group_page_in_the_rotation)
{
	uint8_t b[8];
	int gap;

	init_group(&lm, RADIANT_LIGHT_MODE_BEACON);
	zassert_equal(next_f9(&lm, 40, b), -1, "no domain yet");
	radiant_light_master_group_set(&lm, 4242u, 3u);
	zassert_true(next_f9(&lm, 8, b) > 0);
	zassert_equal(b[5] | (b[6] << 8), 4242u);
	zassert_equal(b[7], 3u);
	zassert_false(f9_relay);
	zassert_equal(f9_pos, radiant_light_master_cycle_pos(&lm, 1000u));
	gap = next_f9(&lm, 9, b);
	zassert_equal(gap, (int)RADIANT_LIGHT_GROUP_EVERY);

	/* A page 1 event takes the slot: the 0xF9 is owed, not dropped. */
	for (int i = 0; i < 7; i++) {
		radiant_light_master_tick(&lm);
		radiant_light_master_next_at(&lm, b, 1000u);
	}
	set_mode_cmd(&lm, 0u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	gap = next_f9(&lm, 9, b);
	zassert_equal(gap, 1 + (int)RADIANT_LIGHT_EVENT_REPEATS, "after the event repeats");

	/* Mode 0 with beam "keep" changes nothing: Edge's "off" turns it off. */
	zassert_equal(radiant_light_master_rx(&lm, edge_off_all), 0);
	zassert_equal(lm.mode, 0u);
	zassert_equal(radiant_light_master_group_role(&lm), RADIANT_LIGHT_SYNC_OFF);
	zassert_equal(next_f9(&lm, 40, b), -1, "mode 0: nothing to sync");

	init_tail(&lm); /* built without group sync */
	set_mode_cmd(&lm, 0u, RADIANT_LIGHT_MODE_BEACON);
	radiant_light_master_group_set(&lm, 4242u, 3u);
	zassert_equal(radiant_light_master_group_role(&lm), RADIANT_LIGHT_SYNC_OFF);
	zassert_equal(next_f9(&lm, 40, b), -1);
}

/* 0xFA: off until switched off, page 1 echoes seq; on a main the marker
 * carries it to the secondaries; another light's index is not taken; a
 * light built without group sync ignores it (no echo). */
ZTEST(radiant_light_master, test_group_cmd)
{
	struct radiant_light_group_cmd c = {.index = 0u, .seq = 0x42u, .on = false};
	struct radiant_light_action_args a;
	struct radiant_light_phase ph;
	uint8_t b[8];
	bool acked;

	init_group(&lm, RADIANT_LIGHT_MODE_BEACON);
	zassert_equal(radiant_light_master_group_role(&lm), RADIANT_LIGHT_SYNC_LEAD);
	zassert_equal(radiant_light_group_cmd_encode(&c, b), 0);
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(radiant_light_master_group_role(&lm), RADIANT_LIGHT_SYNC_OFF);
	zassert_equal(next_page(&lm, b), RADIANT_PROFILE_LIGHT_PAGE_STATE);
	zassert_equal(b[4], 0x42u, "seq echoed");

	connect_main(&lm, 1u);
	(void)radiant_light_master_action(&lm, &a);
	for (int i = 0; i < 20; i++) {
		radiant_light_master_tick(&lm);
		zassert_equal(radiant_light_master_next_shared(&lm, b, &acked), 0);
		if (radiant_light_phase_decode(b, &ph) == 0) {
			break;
		}
	}
	zassert_true(ph.sync_off, "the network leaves as one unit");

	c.on = true;
	c.index = 2u;
	c.seq = 0x43u;
	(void)radiant_light_group_cmd_encode(&c, b);
	zassert_equal(radiant_light_master_rx(&lm, b), -ENOTSUP, "a secondary's index");
	c.index = 1u;
	(void)radiant_light_group_cmd_encode(&c, b);
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(radiant_light_master_group_role(&lm), RADIANT_LIGHT_SYNC_LEAD);

	init_tail(&lm);
	set_mode_cmd(&lm, 0u, RADIANT_LIGHT_MODE_BEACON);
	c.index = 0u;
	c.seq = 0x44u;
	(void)radiant_light_group_cmd_encode(&c, b);
	zassert_equal(radiant_light_master_rx(&lm, b), -ENOTSUP, "built without it");
	zassert_equal(next_page(&lm, b), RADIANT_PROFILE_LIGHT_PAGE_STATE);
	zassert_not_equal(b[4], 0x44u, "no echo: the controller reports failed");
}

/* A secondary follows its RadiANT main while markers come; 10 s without
 * one means a foreign main, and it leads; a marker saying off turns it off. */
ZTEST(radiant_light_master, test_group_role_of_a_secondary)
{
	struct radiant_light_phase ph = {.mode = RADIANT_LIGHT_MODE_BEACON, .net_count = 9u};
	uint8_t b[8];

	init_group(&lm, RADIANT_LIGHT_MODE_BEACON);
	join(&lm, 2u);
	zassert_equal(radiant_light_master_group_role(&lm), RADIANT_LIGHT_SYNC_OFF,
		      "just connected: waits for a marker");
	for (uint32_t i = 0u; i < RADIANT_LIGHT_FOREIGN_MSGS; i++) {
		radiant_light_master_tick(&lm);
	}
	zassert_equal(radiant_light_master_group_role(&lm), RADIANT_LIGHT_SYNC_LEAD,
		      "10 s without one: a foreign main");
	zassert_equal(radiant_light_phase_encode(&ph, b), 0);
	zassert_equal(radiant_light_master_rx_shared(&lm, b), 0);
	zassert_equal(radiant_light_master_group_role(&lm), RADIANT_LIGHT_SYNC_FOLLOW);
	for (uint32_t i = 0u; i < RADIANT_LIGHT_FOREIGN_MSGS - 1u; i++) {
		radiant_light_master_tick(&lm);
	}
	zassert_equal(radiant_light_master_group_role(&lm), RADIANT_LIGHT_SYNC_FOLLOW);
	radiant_light_master_tick(&lm);
	zassert_equal(radiant_light_master_group_role(&lm), RADIANT_LIGHT_SYNC_LEAD, "10 s");
	ph.sync_off = true;
	(void)radiant_light_phase_encode(&ph, b);
	zassert_equal(radiant_light_master_rx_shared(&lm, b), 0);
	zassert_equal(radiant_light_master_group_role(&lm), RADIANT_LIGHT_SYNC_OFF);

	/* A follower's 0xF9 is marked relay. */
	ph.sync_off = false;
	(void)radiant_light_phase_encode(&ph, b);
	zassert_equal(radiant_light_master_rx_shared(&lm, b), 0);
	radiant_light_master_group_set(&lm, 4242u, 3u | RADIANT_LIGHT_GROUP_RELAY);
	zassert_true(next_f9(&lm, 8, b) > 0);
	zassert_true(f9_relay);
}

/* A small move back is held too (no dark segment grows) but does not count
 * as busy: the 0xF9 goes on; it is taken in the next flash. Forward is at
 * once. */
ZTEST(radiant_light_master, test_group_small_correction)
{
	uint16_t p0;

	init_group(&lm, RADIANT_LIGHT_MODE_BEACON);
	for (int i = 0; i < 5; i++) {
		radiant_light_master_tick(&lm);
	}
	zassert_equal(radiant_light_master_level(&lm, 0u, NULL), RADIANT_PROFILE_LIGHT_LEVEL_OFF);
	p0 = radiant_light_master_cycle_pos(&lm, 0u);
	radiant_light_master_group_correct(&lm, -600);
	zassert_false(radiant_light_master_group_busy(&lm), "small: the 0xF9 goes on");
	zassert_equal(radiant_light_master_cycle_pos(&lm, 0u), p0, "dark: nothing moves yet");
	for (int i = 0; i < 16; i++) {
		radiant_light_master_tick(&lm);
	}
	zassert_equal(lm.hold_left, 0u, "taken in the next flash");
	/* Within the commit's rounding (down, never into the dark before). */
	zassert_within((int16_t)(uint16_t)(radiant_light_master_cycle_pos(&lm, 0u) -
					   (uint16_t)(p0 + 16u * 4084u - 600u)),
		       0, 2);
	p0 = radiant_light_master_cycle_pos(&lm, 0u);
	radiant_light_master_group_correct(&lm, 5000);
	zassert_equal(radiant_light_master_cycle_pos(&lm, 0u), p0, "applied at the tick");
	radiant_light_master_tick(&lm);
	zassert_equal((uint16_t)(p0 + 4084u + 5000u), radiant_light_master_cycle_pos(&lm, 0u),
		      "forward: at once (never asked large by the sync module)");
	radiant_light_master_group_correct(&lm, -4400 - 4084 * 3);
	zassert_true(radiant_light_master_group_busy(&lm), "large back: busy, from the call");
}

/* Runs `msgs` messages sampling the level every ms; the longest dark and
 * the longest and shortest lit runs seen whole. */
struct runs {
	uint32_t dark_max;
	uint32_t lit_max;
	uint32_t lit_min;
};

static struct runs run_levels(struct radiant_light_master *m, uint32_t msgs)
{
	struct runs r = {0u, 0u, 0xFFFFFFFFu};
	bool started = false; /* the first run is partial: not measured */
	bool lit = radiant_light_master_level(m, 0u, NULL) != RADIANT_PROFILE_LIGHT_LEVEL_OFF;
	uint64_t run_us = 0u;

	/* Sampled every ms, timed in us: a message is not a whole number of ms. */
	for (uint32_t k = 0u; k < msgs; k++) {
		for (uint32_t us = 0u; us < MSG_US_T; us += 1000u) {
			uint64_t t = (uint64_t)k * MSG_US_T + us;
			bool l = radiant_light_master_level(m, us, NULL) !=
				 RADIANT_PROFILE_LIGHT_LEVEL_OFF;

			if (l != lit) {
				uint32_t len = (uint32_t)((t - run_us + 500u) / 1000u);

				if (started && lit) {
					r.lit_max = MAX(r.lit_max, len);
					r.lit_min = MIN(r.lit_min, len);
				} else if (started) {
					r.dark_max = MAX(r.dark_max, len);
				}
				started = true;
				lit = l;
				run_us = t;
			}
		}
		radiant_light_master_tick(m);
	}
	return r;
}

/* Invariant 2: a large correction back is absorbed only by holding lit
 * segments, at most 250 ms per flash, never a longer dark, never a cut
 * segment; when done the phase has moved by exactly the correction. */
ZTEST(radiant_light_master, test_group_hold_only_lengthens_flashes)
{
	static const uint8_t modes[] = {RADIANT_LIGHT_MODE_BEACON,
					RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH,
					RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH};

	for (size_t i = 0u; i < ARRAY_SIZE(modes); i++) {
		struct radiant_profile_light_mode_desc d;
		uint32_t seg_ms;
		uint32_t dark_ms = 0u;
		uint32_t lit_ms = 0u;
		uint16_t p0;
		struct runs r;

		init_group(&lm, modes[i]);
		zassert_equal(radiant_light_master_mode_desc(&lm, modes[i], &d), 0);
		seg_ms = d.segment_10ms * 10u;
		for (uint8_t s = 0u; s < radiant_profile_light_mode_segments(&d); s++) {
			if (d.seg[s] == RADIANT_PROFILE_LIGHT_LEVEL_OFF) {
				dark_ms += seg_ms;
			} else {
				lit_ms += seg_ms;
			}
		}
		for (int k = 0; k < 3; k++) {
			radiant_light_master_tick(&lm);
		}
		p0 = radiant_light_master_cycle_pos(&lm, 0u);
		radiant_light_master_group_correct(&lm, -32000); /* ~977 ms back */
		r = run_levels(&lm, 160u);                      /* ~20 s */
		zassert_false(radiant_light_master_group_busy(&lm), "mode %u: absorbed", modes[i]);
		zassert_true(r.dark_max <= dark_ms + 2u, "mode %u: dark %u > %u", modes[i],
			     r.dark_max, dark_ms);
		zassert_true(r.lit_min + 2u >= lit_ms, "mode %u: a flash cut to %u", modes[i],
			     r.lit_min);
		zassert_true(r.lit_max <= lit_ms + 250u + 2u, "mode %u: a flash held %u",
			     modes[i], r.lit_max);
		zassert_true(r.lit_max > lit_ms + 100u, "mode %u: the hold showed", modes[i]);
		zassert_true(lm.held_max <= RADIANT_LIGHT_HOLD_BUDGET);
		/* Phase now = p0 + 160 messages - 32000 counts. */
		zassert_within((int16_t)(uint16_t)(radiant_light_master_cycle_pos(&lm, 0u) -
						   (uint16_t)(p0 + 160u * 4084u - 32000u)),
			       0, 2, "mode %u: moved by the correction", modes[i]);
	}
}

/* A mode with no phase (steady) takes a large correction at once. */
ZTEST(radiant_light_master, test_group_hold_in_a_steady_mode_is_immediate)
{
	uint16_t p0;

	init_group(&lm, RADIANT_PROFILE_LIGHT_MODE_STEADY_100);
	p0 = radiant_light_master_cycle_pos(&lm, 0u);
	radiant_light_master_group_correct(&lm, -20000);
	zassert_false(radiant_light_master_group_busy(&lm));
	radiant_light_master_tick(&lm);
	zassert_equal(radiant_light_master_cycle_pos(&lm, 0u), (uint16_t)(p0 + 4084u - 20000u));

	/* A hold under way when the mode turns steady: the rest at once. */
	init_group(&lm, RADIANT_LIGHT_MODE_BEACON);
	p0 = radiant_light_master_cycle_pos(&lm, 0u);
	radiant_light_master_group_correct(&lm, -20000);
	radiant_light_master_tick(&lm);
	zassert_true(radiant_light_master_group_busy(&lm), "dark: still to hold");
	set_mode_cmd(&lm, 0u, RADIANT_PROFILE_LIGHT_MODE_STEADY_100);
	radiant_light_master_tick(&lm);
	zassert_false(radiant_light_master_group_busy(&lm));
	zassert_equal(radiant_light_master_cycle_pos(&lm, 0u),
		      (uint16_t)(p0 + 2u * 4084u - 20000u));
}

/* A secondary found ahead of its main's marker by more than 20 ms holds
 * rather than jumping back over a dark segment; behind, it jumps. */
ZTEST(radiant_light_master, test_secondary_ahead_of_its_marker_holds)
{
	struct radiant_light_phase ph = {.mode = RADIANT_LIGHT_MODE_BEACON, .net_count = 100u};
	uint8_t b[8];

	init_group(&lm, RADIANT_LIGHT_MODE_BEACON);
	join(&lm, 2u); /* the Edge's Connect sets steady: back to a flash */
	set_mode_cmd(&lm, 2u, RADIANT_LIGHT_MODE_BEACON);
	zassert_equal(lm.mode, RADIANT_LIGHT_MODE_BEACON);
	(void)radiant_light_phase_encode(&ph, b);
	zassert_equal(radiant_light_master_rx_shared(&lm, b), 0);
	zassert_equal(net_count(&lm), 100u, "first marker: set");
	radiant_light_master_tick(&lm);
	ph.net_count = 100u; /* the main held a message's worth */
	(void)radiant_light_phase_encode(&ph, b);
	zassert_equal(radiant_light_master_rx_shared(&lm, b), 0);
	zassert_equal(net_count(&lm), 101u, "not jumped back");
	zassert_true(radiant_light_master_group_busy(&lm));
	zassert_equal(lm.hold_left, 4084u);

	ph.net_count = 110u; /* behind: jump */
	(void)radiant_light_phase_encode(&ph, b);
	zassert_equal(radiant_light_master_rx_shared(&lm, b), 0);
	zassert_equal(net_count(&lm), 110u);
	zassert_false(radiant_light_master_group_busy(&lm));
}

/* A standalone light in group sync keeps its phase across a mode change
 * (Stage 1's restart at the press is for lights without group sync). */
ZTEST(radiant_light_master, test_group_light_keeps_phase_across_mode_change)
{
	uint16_t p;

	init_group(&lm, RADIANT_LIGHT_MODE_BEACON);
	for (int i = 0; i < 37; i++) {
		radiant_light_master_tick(&lm);
	}
	p = radiant_light_master_cycle_pos(&lm, 0u);
	set_mode_cmd(&lm, 0u, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH);
	zassert_equal(radiant_light_master_cycle_pos(&lm, 0u), p);
}

/* Invariant 1: with no tick at all for 10 min (radio silent), the pattern
 * runs on at its period from the local clock, hold or not. */
ZTEST(radiant_light_master, test_radio_silent_light_keeps_its_pattern)
{
	init_group(&lm, RADIANT_LIGHT_MODE_BEACON);
	radiant_light_master_group_correct(&lm, -20000);
	radiant_light_master_tick(&lm); /* the hold starts */
	zassert_true(radiant_light_master_group_busy(&lm));
	for (uint32_t s = 0u; s < 600u; s += 7u) {
		uint32_t lit = 0u;

		for (uint32_t ms = 0u; ms < 1000u; ms++) {
			lit += radiant_light_master_level(&lm, s * 1000000u + ms * 1000u, NULL) !=
			       RADIANT_PROFILE_LIGHT_LEVEL_OFF;
		}
		zassert_true(lit >= 99u && lit <= 101u + 250u, "s %u: lit %u ms", s, lit);
	}
}

/* The 2 s cycle position runs on across the 16-bit count wrap. */
ZTEST(radiant_light_master, test_cycle_pos_across_the_wrap)
{
	uint16_t prev;

	init_group(&lm, RADIANT_LIGHT_MODE_BEACON);
	lm.tick = 65530u;
	lm.phase_origin = 0u;
	prev = radiant_light_master_cycle_pos(&lm, 0u);
	for (int i = 0; i < 12; i++) {
		radiant_light_master_tick(&lm);
		zassert_equal((uint16_t)(radiant_light_master_cycle_pos(&lm, 0u) - prev), 4084u);
		prev = radiant_light_master_cycle_pos(&lm, 0u);
	}
}

/* ── Overrides: page 34 brake, auto intensity, a maker's ─────────────── */

/* Page 1's intensity byte, from the next page 1 sent. */
static uint8_t page1_intensity(struct radiant_light_master *m)
{
	struct radiant_profile_light_state st;
	uint8_t b[8];

	for (int i = 0; i < 8; i++) {
		if (next_page(m, b) == RADIANT_PROFILE_LIGHT_PAGE_STATE) {
			zassert_equal(radiant_profile_light_decode_state(b, &st), 0);
			return st.intensity;
		}
	}
	zassert_unreachable("no page 1");
	return 0u;
}

/* Byte 5 of page 34: keep focus (as the Edge sends) and the two settings. */
#define B5(brake, autos) ((uint8_t)(0x10u | ((brake) << 2) | (autos)))
/* 5000 ms in messages of 4084/32768 s, rounded up. */
#define BRAKE_MSGS 41u

static void init_brake(struct radiant_light_master *m, bool sync_brake)
{
	struct radiant_light_master_cfg c = tail_cfg();

	c.sync_brake = sync_brake;
	c.initial_mode = RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH; /* dark at 0 */
	zassert_equal(radiant_light_master_init(m, &c), 0);
}

static void send34(struct radiant_light_master *m, uint8_t byte5, uint8_t mode, uint8_t adj)
{
	uint8_t b[8];

	settings(b, 0u, 0u, byte5, mode, adj);
	zassert_equal(radiant_light_master_rx(m, b), 0);
}

/* 7.18.7: force lights the brake over the pattern, which runs on beneath
 * it; page 1 says 0xFD; cancel ends it. Page 2 advertises the capability. */
ZTEST(radiant_light_master, test_page34_brake_force_and_cancel)
{
	struct radiant_profile_light_caps caps;
	uint8_t b[8];

	init_brake(&lm, true);
	while (next_page(&lm, b) != RADIANT_PROFILE_LIGHT_PAGE_CAPS) {
	}
	zassert_equal(radiant_profile_light_decode_caps(b, &caps), 0);
	zassert_true(caps.sync_brake, "page 2 byte 6 bit 7");
	zassert_equal(radiant_light_master_output(&lm, 0u), RADIANT_PROFILE_LIGHT_LEVEL_OFF);
	zassert_equal(page1_intensity(&lm), 100u);

	send34(&lm, B5(1u, 0u), 0u, 0xFFu);
	zassert_equal(lm.mode, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH, "not a mode change");
	zassert_equal(radiant_light_master_level(&lm, 0u, NULL), RADIANT_PROFILE_LIGHT_LEVEL_OFF,
		      "the pattern runs on beneath");
	zassert_equal(radiant_light_master_output(&lm, 0u), RADIANT_PROFILE_LIGHT_LEVEL_HIGH);
	zassert_equal(radiant_light_master_overrides(&lm), BIT(RADIANT_LIGHT_OVR_BRAKE));
	zassert_equal(page1_intensity(&lm), RADIANT_PROFILE_LIGHT_INTENSITY_BRAKE);
	for (uint32_t us = 0u; us < 2000000u; us += 10000u) {
		zassert_equal(radiant_light_master_output(&lm, us), RADIANT_PROFILE_LIGHT_LEVEL_HIGH,
			      "lit through the dark segment at %u us", us);
	}

	send34(&lm, B5(2u, 0u), 0u, 0xFFu);
	zassert_equal(radiant_light_master_overrides(&lm), 0u);
	zassert_equal(radiant_light_master_output(&lm, 0u), RADIANT_PROFILE_LIGHT_LEVEL_OFF);
	zassert_equal(page1_intensity(&lm), 100u);
}

/* 7.18.7 gives no length: a force without a cancel ends BRAKE_MSGS
 * messages (5 s) after the last force; a repeated force restarts it. */
ZTEST(radiant_light_master, test_page34_brake_times_out)
{
	init_brake(&lm, true);
	send34(&lm, B5(1u, 0u), 0u, 0xFFu);
	for (uint32_t k = 0u; k < 30u; k++) {
		radiant_light_master_tick(&lm);
	}
	send34(&lm, B5(1u, 0u), 0u, 0xFFu);
	for (uint32_t k = 0u; k < BRAKE_MSGS - 1u; k++) {
		radiant_light_master_tick(&lm);
		zassert_not_equal(radiant_light_master_overrides(&lm), 0u, "on at %u", k);
	}
	radiant_light_master_tick(&lm);
	zassert_equal(radiant_light_master_overrides(&lm), 0u, "5 s after the last force");
	zassert_equal(lm.event_left, RADIANT_LIGHT_EVENT_REPEATS, "page 1 tells the end");
	zassert_equal(page1_intensity(&lm), 100u);
}

/* Off stays dark: a force in mode 0 does nothing, and switching off ends
 * a brake under way, which does not come back with the next lit mode. A
 * light without sync_brake ignores the bits and does not advertise them. */
ZTEST(radiant_light_master, test_page34_brake_off_and_unsupported)
{
	struct radiant_profile_light_caps caps;
	uint8_t b[8];

	init_brake(&lm, true);
	send34(&lm, B5(0u, 0u), 0u, 0xFFu);
	settings(b, 0u, 0u, B5(0u, 0u), 0u, 0xFFu);
	b[6] = RADIANT_PROFILE_LIGHT_BEAM_OFF;
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(lm.mode, 0u);
	send34(&lm, B5(1u, 0u), 0u, 0xFFu);
	zassert_equal(radiant_light_master_overrides(&lm), 0u);
	zassert_equal(radiant_light_master_output(&lm, 0u), RADIANT_PROFILE_LIGHT_LEVEL_OFF);
	zassert_not_equal(page1_intensity(&lm), RADIANT_PROFILE_LIGHT_INTENSITY_BRAKE);

	send34(&lm, B5(0u, 0u), RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH, 0xFFu);
	send34(&lm, B5(1u, 0u), 0u, 0xFFu);
	zassert_not_equal(radiant_light_master_overrides(&lm), 0u);
	settings(b, 0u, 0u, B5(0u, 0u), 0u, 0xFFu);
	b[6] = RADIANT_PROFILE_LIGHT_BEAM_OFF;
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	send34(&lm, B5(0u, 0u), RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH, 0xFFu);
	zassert_equal(radiant_light_master_overrides(&lm), 0u, "ended by the switch-off");

	init_brake(&lm, false);
	while (next_page(&lm, b) != RADIANT_PROFILE_LIGHT_PAGE_CAPS) {
	}
	zassert_equal(radiant_profile_light_decode_caps(b, &caps), 0);
	zassert_false(caps.sync_brake);
	send34(&lm, B5(1u, 0u), 0u, 0xFFu);
	zassert_equal(radiant_light_master_overrides(&lm), 0u);
	zassert_equal(lm.seq, 0x90u, "still echoed: the command was taken");
}

/* A main light forwards a brake for every light unchanged (byte 5 kept)
 * and brakes itself. */
ZTEST(radiant_light_master, test_page34_brake_forwarded_by_a_main)
{
	struct radiant_light_master_cfg c = tail_cfg();
	uint8_t b[8];
	bool acked;

	c.sync_brake = true;
	c.initial_mode = RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	connect_main(&lm, 1u);
	send34(&lm, B5(1u, 0u), 0u, 0xFFu);
	zassert_not_equal(radiant_light_master_overrides(&lm), 0u);
	zassert_equal(lm.fwd_left, 2u, "a broadcast to every secondary goes twice");
	zassert_equal(radiant_light_master_next_shared(&lm, b, &acked), 0);
	radiant_profile_light_from_shared(b);
	zassert_equal(b[0], RADIANT_PROFILE_LIGHT_PAGE_SETTINGS);
	zassert_equal(b[5], B5(1u, 0u));
}

/* 7.18.6: auto intensity on and off; page 1 says 0xFE and apply() gets
 * 0xFE while it is on; a chosen percentage ends it; ignored unless the
 * light advertises it (page 2 byte 2 bit 0). */
ZTEST(radiant_light_master, test_page34_auto_intensity)
{
	struct radiant_light_master_cfg c = tail_cfg();
	struct radiant_profile_light_caps caps;
	uint8_t b[8];

	c.auto_intensity = true;
	c.initial_mode = RADIANT_PROFILE_LIGHT_MODE_STEADY_100;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	while (next_page(&lm, b) != RADIANT_PROFILE_LIGHT_PAGE_CAPS) {
	}
	zassert_equal(radiant_profile_light_decode_caps(b, &caps), 0);
	zassert_true(caps.auto_intensity);

	send34(&lm, B5(0u, 2u), 0u, 0xFFu);
	zassert_equal(page1_intensity(&lm), RADIANT_PROFILE_LIGHT_INTENSITY_AUTO);
	zassert_equal(applied_intensity, RADIANT_PROFILE_LIGHT_INTENSITY_AUTO);
	send34(&lm, B5(0u, 0u), 0u, 0xFFu);
	zassert_equal(page1_intensity(&lm), RADIANT_PROFILE_LIGHT_INTENSITY_AUTO, "0 keeps it");
	send34(&lm, B5(0u, 3u), 0u, 0xFFu);
	zassert_equal(page1_intensity(&lm), RADIANT_PROFILE_LIGHT_INTENSITY_AUTO,
		      "3 (reserved) keeps it");
	send34(&lm, B5(0u, 1u), 0u, 0xFFu);
	zassert_equal(page1_intensity(&lm), 100u);
	zassert_equal(applied_intensity, 100u);

	send34(&lm, B5(0u, 2u), 0u, 0xFFu);
	send34(&lm, (uint8_t)(B5(0u, 0u) | 0x20u), 0u, 40u);
	zassert_equal(page1_intensity(&lm), 40u, "a chosen level ends auto");

	c.auto_intensity = false;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	send34(&lm, B5(0u, 2u), 0u, 0xFFu);
	zassert_equal(page1_intensity(&lm), 100u, "not advertised: ignored");
}

/* A maker's own override: drawn over the pattern for its time, never a
 * mode; brake and maker sources apart in the mask; off stays dark. */
ZTEST(radiant_light_master, test_maker_override)
{
	init_brake(&lm, false);
	zassert_equal(radiant_light_master_override(&lm, RADIANT_LIGHT_OVERRIDES,
						    RADIANT_PROFILE_LIGHT_LEVEL_HIGH, 100u),
		      -EINVAL);
	zassert_equal(radiant_light_master_override(&lm, RADIANT_LIGHT_OVR_MAKER,
						    RADIANT_PROFILE_LIGHT_LEVEL_HIGH + 1u, 100u),
		      -EINVAL);
	zassert_equal(radiant_light_master_override(NULL, RADIANT_LIGHT_OVR_MAKER,
						    RADIANT_PROFILE_LIGHT_LEVEL_MED, 100u),
		      -EINVAL);
	zassert_equal(radiant_light_master_override(&lm, RADIANT_LIGHT_OVR_MAKER,
						    RADIANT_PROFILE_LIGHT_LEVEL_MED, 1000u),
		      0);
	zassert_equal(radiant_light_master_overrides(&lm), BIT(RADIANT_LIGHT_OVR_MAKER));
	zassert_equal(radiant_light_master_output(&lm, 0u), RADIANT_PROFILE_LIGHT_LEVEL_MED);
	zassert_equal(radiant_light_master_output(&lm, 1500000u), RADIANT_PROFILE_LIGHT_LEVEL_HIGH,
		      "the brighter: the pattern's flash");
	zassert_equal(page1_intensity(&lm), 100u, "only a brake source says 0xFD");
	for (int k = 0; k < 9; k++) {
		radiant_light_master_tick(&lm);
	}
	zassert_equal(radiant_light_master_overrides(&lm), 0u, "1000 ms: 9 messages");

	zassert_equal(radiant_light_master_override(&lm, RADIANT_LIGHT_OVR_BRAKE_LOCAL,
						    RADIANT_PROFILE_LIGHT_LEVEL_HIGH,
						    RADIANT_LIGHT_OVR_UNTIL_CLEARED),
		      0);
	zassert_equal(page1_intensity(&lm), RADIANT_PROFILE_LIGHT_INTENSITY_BRAKE,
		      "the light's own brake says 0xFD too");
	for (int k = 0; k < 1000; k++) {
		radiant_light_master_tick(&lm);
	}
	zassert_equal(radiant_light_master_overrides(&lm), BIT(RADIANT_LIGHT_OVR_BRAKE_LOCAL),
		      "held until cleared");
	zassert_equal(radiant_light_master_override(&lm, RADIANT_LIGHT_OVR_BRAKE_LOCAL,
						    RADIANT_PROFILE_LIGHT_LEVEL_OFF, 0u),
		      0);
	zassert_equal(radiant_light_master_overrides(&lm), 0u);
}

static void init_brake_only(struct radiant_light_master *m, uint8_t initial_mode)
{
	struct radiant_light_master_cfg c = tail_cfg();

	c.sync_brake = true;
	c.auto_intensity = true;
	c.brake_only_mode = true;
	c.initial_mode = initial_mode;
	zassert_equal(radiant_light_master_init(m, &c), 0);
}

/* Page 1's mode, from the next page 1 sent. */
static uint8_t page1_mode(struct radiant_light_master *m)
{
	struct radiant_profile_light_state st;
	uint8_t b[8];

	while (next_page(m, b) != RADIANT_PROFILE_LIGHT_PAGE_STATE) {
	}
	zassert_equal(radiant_profile_light_decode_state(b, &st), 0);
	return st.mode;
}

static void expect_dark(struct radiant_light_master *m)
{
	for (uint32_t us = 0u; us < 2000000u; us += 50000u) {
		zassert_equal(radiant_light_master_output(m, us), RADIANT_PROFILE_LIGHT_LEVEL_OFF,
			      "lit at %u us", us);
	}
}

/* Owner ruling 78: two dark states. Mode 61 is dark, lights for a brake and
 * goes dark again; mode 0 stays dark whatever comes. Page 1 tells which. */
ZTEST(radiant_light_master, test_brake_only_mode_and_truly_off)
{
	uint8_t b[8];

	init_brake_only(&lm, 0u);
	send34(&lm, B5(0u, 0u), RADIANT_LIGHT_MODE_BRAKE_ONLY, 0xFFu);
	zassert_equal(applied_mode, RADIANT_LIGHT_MODE_BRAKE_ONLY);
	zassert_equal(applied_intensity, 0u);
	zassert_equal(page1_mode(&lm), RADIANT_LIGHT_MODE_BRAKE_ONLY);
	zassert_equal(page1_intensity(&lm), 0u);
	expect_dark(&lm);

	send34(&lm, B5(1u, 0u), 0u, 0xFFu);
	zassert_equal(radiant_light_master_output(&lm, 0u), RADIANT_PROFILE_LIGHT_LEVEL_HIGH);
	zassert_equal(page1_mode(&lm), RADIANT_LIGHT_MODE_BRAKE_ONLY);
	zassert_equal(page1_intensity(&lm), RADIANT_PROFILE_LIGHT_INTENSITY_BRAKE);
	send34(&lm, B5(2u, 0u), 0u, 0xFFu);
	expect_dark(&lm);
	zassert_equal(page1_intensity(&lm), 0u);

	/* A lost cancel ends too, and the light's own sensor counts. */
	send34(&lm, B5(1u, 0u), 0u, 0xFFu);
	for (uint32_t k = 0u; k < BRAKE_MSGS; k++) {
		zassert_equal(radiant_light_master_output(&lm, 0u),
			      RADIANT_PROFILE_LIGHT_LEVEL_HIGH);
		radiant_light_master_tick(&lm);
	}
	expect_dark(&lm);
	zassert_equal(radiant_light_master_override(&lm, RADIANT_LIGHT_OVR_BRAKE_LOCAL,
						    RADIANT_PROFILE_LIGHT_LEVEL_HIGH, 1000u), 0);
	zassert_equal(radiant_light_master_output(&lm, 0u), RADIANT_PROFILE_LIGHT_LEVEL_HIGH);

	/* A head unit's plain off, mid-brake: dark, and no brake lights it. */
	settings(b, 0u, 0u, B5(0u, 0u), 0u, 0xFFu);
	b[6] = RADIANT_PROFILE_LIGHT_BEAM_OFF;
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(page1_mode(&lm), 0u);
	expect_dark(&lm);
	send34(&lm, B5(1u, 0u), 0u, 0xFFu);
	expect_dark(&lm);
	zassert_equal(radiant_light_master_override(&lm, RADIANT_LIGHT_OVR_BRAKE_LOCAL,
						    RADIANT_PROFILE_LIGHT_LEVEL_HIGH, 1000u), 0);
	expect_dark(&lm);
	zassert_equal(radiant_light_master_overrides(&lm), 0u);
	zassert_equal(page1_mode(&lm), 0u);
	zassert_equal(page1_intensity(&lm), 0u);
}

/* The mode is kept as any other: through a turn signal, a disconnect and
 * the controller timeout. No intensity or auto setting gives it a light. */
ZTEST(radiant_light_master, test_brake_only_mode_is_kept)
{
	static const uint8_t disc_all[8] = {0x20, 0x00, 0x04, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
	uint8_t keep[8];
	uint8_t b[8];

	/* The Edge's Connect asks for steady; this one keeps the mode. */
	memcpy(keep, edge_connect_main, 8u);
	keep[2] = 0u;
	keep[4] &= (uint8_t)~0x18u;
	init_brake_only(&lm, RADIANT_LIGHT_MODE_BRAKE_ONLY);
	zassert_equal(page1_intensity(&lm), 0u);
	zassert_equal(radiant_light_master_rx(&lm, keep), 0);
	zassert_equal(lm.role, RADIANT_LIGHT_MAIN);
	send34(&lm, (uint8_t)(B5(0u, 0u) | 0x20u), 0u, 60u);
	zassert_equal(page1_intensity(&lm), 0u);
	send34(&lm, B5(0u, 2u), 0u, 0xFFu);
	zassert_equal(page1_intensity(&lm), 0u);
	send34(&lm, B5(0u, 1u), 0u, 0xFFu);
	expect_dark(&lm);

	send34(&lm, B5(0u, 0u), RADIANT_PROFILE_LIGHT_MODE_TURN_L_SELF, 0xFFu);
	for (uint32_t k = 0u; k < 40u; k++) {
		radiant_light_master_tick(&lm);
	}
	zassert_equal(lm.mode, RADIANT_LIGHT_MODE_BRAKE_ONLY);
	expect_dark(&lm);

	zassert_equal(radiant_light_master_rx(&lm, disc_all), 0);
	zassert_equal(lm.role, RADIANT_LIGHT_UNCONNECTED);
	zassert_equal(lm.mode, RADIANT_LIGHT_MODE_BRAKE_ONLY);
	zassert_equal(radiant_light_master_rx(&lm, keep), 0);
	zassert_equal(lm.role, RADIANT_LIGHT_MAIN);
	for (uint32_t k = 0u; k <= RADIANT_LIGHT_CONTROLLER_TIMEOUT_MSGS; k++) {
		radiant_light_master_next(&lm, b);
	}
	zassert_equal(lm.role, RADIANT_LIGHT_UNCONNECTED);
	zassert_equal(lm.mode, RADIANT_LIGHT_MODE_BRAKE_ONLY);
}

/* Page 2 counts it, page 5 says steady with every level off, and the
 * maker's own modes start below it. Not offered: refused whole. */
ZTEST(radiant_light_master, test_brake_only_mode_described)
{
	struct radiant_light_master_cfg c = tail_cfg();
	struct radiant_profile_light_mode_desc d;
	struct radiant_profile_light_caps caps;
	uint8_t b[8];

	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	zassert_equal(radiant_light_master_mode_desc(&lm, RADIANT_LIGHT_MODE_BRAKE_ONLY, &d),
		      -ENOTSUP);
	settings(b, 0u, 0u, B5(0u, 0u), RADIANT_LIGHT_MODE_BRAKE_ONLY, 0xFFu);
	zassert_equal(radiant_light_master_rx(&lm, b), -ENOTSUP);
	while (next_page(&lm, b) != RADIANT_PROFILE_LIGHT_PAGE_CAPS) {
	}
	zassert_equal(radiant_profile_light_decode_caps(b, &caps), 0);
	zassert_equal(caps.n_modes, 7u);

	c.brake_only_mode = true;
	c.custom[0].pattern = RADIANT_PROFILE_LIGHT_PATTERN_STEADY;
	c.n_custom = 1u;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	while (next_page(&lm, b) != RADIANT_PROFILE_LIGHT_PAGE_CAPS) {
	}
	zassert_equal(radiant_profile_light_decode_caps(b, &caps), 0);
	zassert_equal(caps.n_modes, 9u);
	zassert_equal(radiant_light_master_mode_desc(&lm, RADIANT_LIGHT_MODE_BRAKE_ONLY, &d), 0);
	zassert_equal(radiant_profile_light_encode_mode(&d, b), 0);
	zassert_equal(b[2], RADIANT_LIGHT_MODE_BRAKE_ONLY);
	zassert_equal(b[3] | b[4] | b[5] | b[6] | b[7], 0u);
	zassert_equal(radiant_light_master_mode_desc(&lm, 60u, &d), 0);
	send34(&lm, B5(0u, 0u), 60u, 0xFFu);
	zassert_equal(radiant_light_master_output(&lm, 0u), RADIANT_PROFILE_LIGHT_LEVEL_HIGH,
		      "a maker's steady mode with no level is still lit");

}

/* A steady-only light has no Beacon pair: mode 61 keeps its number, and 62,
 * 63 and their page 5 are not there. */
ZTEST(radiant_light_master, test_brake_only_mode_without_the_beacon_modes)
{
	struct radiant_light_master_cfg c = tail_cfg();
	struct radiant_profile_light_mode_desc d;
	struct radiant_profile_light_caps caps;
	uint8_t b[8];

	c.std_modes = RADIANT_PROFILE_LIGHT_MODE_BIT(1);
	c.beacon_modes = false;
	c.brake_only_mode = true;
	c.sync_brake = true;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	while (next_page(&lm, b) != RADIANT_PROFILE_LIGHT_PAGE_CAPS) {
	}
	zassert_equal(radiant_profile_light_decode_caps(b, &caps), 0);
	zassert_equal(caps.n_modes, 2u);
	zassert_equal(radiant_light_master_mode_desc(&lm, 62u, &d), -ENOTSUP);
	zassert_equal(radiant_light_master_mode_desc(&lm, 63u, &d), -ENOTSUP);
	zassert_equal(radiant_light_master_set_local_mode(&lm, 63u), -ENOTSUP);
	settings(b, 0u, 0u, B5(0u, 0u), RADIANT_LIGHT_MODE_BRAKE_ONLY, 0xFFu);
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(lm.mode, RADIANT_LIGHT_MODE_BRAKE_ONLY);
	zassert_equal(radiant_light_master_output(&lm, 0u), RADIANT_PROFILE_LIGHT_LEVEL_OFF);
	send34(&lm, B5(1u, 0u), 0u, 0xFFu);
	zassert_equal(radiant_light_master_output(&lm, 0u), RADIANT_PROFILE_LIGHT_LEVEL_HIGH);
}

/* The LED's 32-bit sample from the pattern copy gives what the descriptor
 * gives, in every mode, across ticks, phase moves and long gaps. */
ZTEST(radiant_light_master, test_level_fast_path_matches_the_descriptor)
{
	static const uint8_t modes[] = {1u, 4u, 6u, 7u, 10u, 62u, 63u};
	static const uint32_t uss[] = {0u, 1u, 999u, 62317u, 124633u, 500000u, 2000001u,
				       600000000u, 0xFFFFFFFFu};
	struct radiant_light_master_cfg c = tail_cfg();

	for (size_t i = 0u; i < ARRAY_SIZE(modes); i++) {
		c.initial_mode = modes[i];
		zassert_equal(radiant_light_master_init(&lm, &c), 0);
		for (uint32_t k = 0u; k < 70u; k++) {
			zassert_true(lm.pat.valid &&
				     lm.pat.since == (uint16_t)(lm.tick - lm.phase_origin) &&
				     lm.pat.cnt == lm.phase_cnt,
				     "copy kept current (mode %u, tick %u)", modes[i], k);
			for (size_t j = 0u; j < ARRAY_SIZE(uss); j++) {
				uint8_t s1 = 0xAAu;
				uint8_t s2 = 0x55u;

				lm2 = lm;
				lm2.pat.valid = false;
				zassert_equal(radiant_light_master_level(&lm, uss[j], &s1),
					      radiant_light_master_level(&lm2, uss[j], &s2),
					      "mode %u tick %u us %u", modes[i], k, uss[j]);
				zassert_equal(s1, s2);
			}
			if (k % 7u == 3u) {
				radiant_light_master_group_correct(&lm, 777);
			}
			radiant_light_master_tick(&lm);
		}
	}
}

/* A free secondary slot (index 0) is never a reply's. */
ZTEST(radiant_light_master, test_main_ignores_a_reply_under_index_0)
{
	uint8_t b[8] = {0x00, RADIANT_PROFILE_LIGHT_PAGE_STATE, 0, 0, 0, 0, 0, 0};

	init_tail(&lm);
	connect_main(&lm, 2u);
	zassert_equal(radiant_light_master_rx_shared(&lm, b), -ENOTSUP);
	for (uint8_t i = 0u; i < RADIANT_LIGHT_MAX_SECONDARIES; i++) {
		zassert_false(lm.sec[i].heard);
	}
}

/* ── A mode picked on the light itself ─────────────────────────────────── */

/* Every Light Settings a Garmin Edge sent the PB-03F light while its rider
 * changed modes, in order: archive/benchmarks/2026-12-17-phy62xx-light/
 * edge_main_raw.txt (53 s; the light offered modes 1, 6 and 7 and was main,
 * index 1). A setting comes again every 2 s with the next sequence number
 * and is otherwise the same eight bytes; between them come commands that ask
 * for nothing (mode 0, beam 0) and "off" to every light. */
static const uint8_t edge_log[][8] = {
	{0x22, 0x01, 0xF8, 0x80, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0x28, 0x81, 0x52, 0x10, 0x00, 0xFF},
	{0x22, 0x01, 0x28, 0x82, 0x52, 0x11, 0x06, 0xFF},
	{0x22, 0x01, 0xF8, 0x83, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0xF8, 0x84, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0xF8, 0x85, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0xF8, 0x86, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x00, 0xF8, 0x87, 0x52, 0x10, 0x01, 0xFF},
	{0x22, 0x01, 0xF8, 0x88, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0xF8, 0x89, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0xF8, 0x8A, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x00, 0xF8, 0x8B, 0x52, 0x10, 0x01, 0xFF},
	{0x22, 0x01, 0x28, 0x8C, 0x52, 0x10, 0x1A, 0xFF},
	{0x22, 0x00, 0xF8, 0x8D, 0x52, 0x10, 0x01, 0xFF},
	{0x22, 0x01, 0x28, 0x8E, 0x52, 0x10, 0x1A, 0xFF},
	{0x22, 0x01, 0xF8, 0x8F, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0xF8, 0x90, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x00, 0xF8, 0x91, 0x52, 0x10, 0x01, 0xFF},
	{0x22, 0x01, 0x28, 0x92, 0x52, 0x10, 0x1A, 0xFF},
	{0x22, 0x01, 0xF8, 0x93, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0xF8, 0x94, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x00, 0xF8, 0x95, 0x52, 0x10, 0x01, 0xFF},
	{0x22, 0x01, 0x28, 0x96, 0x52, 0x10, 0x1A, 0xFF},
	{0x22, 0x01, 0xF8, 0x97, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0xF8, 0x98, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x00, 0xF8, 0x99, 0x52, 0x10, 0x01, 0xFF},
	{0x22, 0x01, 0x28, 0x9A, 0x52, 0x10, 0x1A, 0xFF},
	{0x22, 0x01, 0xF8, 0x9B, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0xF8, 0x9C, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0x28, 0x9D, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0xF8, 0x9E, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0xF8, 0x9F, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0xF8, 0xA0, 0x52, 0x10, 0x1E, 0xFF},
	{0x22, 0x01, 0x28, 0xA1, 0x52, 0x10, 0x00, 0xFF},
	{0x22, 0x01, 0xF8, 0xA2, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0x28, 0xA3, 0x52, 0x10, 0x00, 0xFF},
	{0x22, 0x01, 0xF8, 0xA4, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0xF8, 0xA4, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0xF8, 0xA5, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x01, 0xF8, 0xA6, 0x52, 0x10, 0x06, 0xFF},
	{0x22, 0x00, 0xF8, 0xA7, 0x52, 0x10, 0x01, 0xFF},
	{0x22, 0x00, 0xF8, 0xA8, 0x52, 0x10, 0x01, 0xFF},
};

/* As a secondary (con_move.txt there, 108-144 s): the mode of every command
 * the main light (a Varia) passed on, mode 3 repeated as long as it was set. */
static const struct {
	uint8_t mode;
	uint8_t n;
} edge_secondary_log[] = {{3, 10}, {7, 4}, {3, 30}, {7, 10}};

/* What one of those frames asks, read here on its own: 0-63, or -1. */
static int frame_asks(const uint8_t *b)
{
	if ((b[6] & 3u) == RADIANT_PROFILE_LIGHT_BEAM_OFF) {
		return 0;
	}
	return (b[6] >> 2) != 0u ? b[6] >> 2 : -1;
}

/* One controller frame to a light in `role`: straight to a light on its own
 * (index 0) or a main (index 1); to a secondary as its main passes it on,
 * twice when it is for every light. */
static void edge_frame(enum radiant_light_role role, const uint8_t *frame)
{
	uint8_t b[8];

	memcpy(b, frame, 8u);
	if (role == RADIANT_LIGHT_SECONDARY) {
		bool all = b[1] == 0u;

		b[1] = all ? 0u : 2u;
		(void)radiant_profile_light_to_shared(b);
		zassert_equal(radiant_light_master_rx_shared(&lm, b), 0);
		if (all) {
			zassert_equal(radiant_light_master_rx_shared(&lm, b), 0);
		}
		return;
	}
	if (role == RADIANT_LIGHT_UNCONNECTED) {
		b[1] = 0u;
	}
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
}

static void role_setup(enum radiant_light_role role)
{
	init_tail(&lm);
	if (role == RADIANT_LIGHT_MAIN) {
		connect_main(&lm, 1u);
	} else if (role == RADIANT_LIGHT_SECONDARY) {
		zassert_equal(radiant_light_master_rx(&lm, edge_connect_sec), 0);
	}
	zassert_equal(lm.role, role);
}

/* The log in each role, with a press after each of its frames in turn: the
 * pressed mode shows until a frame asks for something other than the frame
 * before the press did, and every frame is confirmed. */
ZTEST(radiant_light_master, test_local_mode_against_the_edge_log)
{
	static const enum radiant_light_role roles[] = {
		RADIANT_LIGHT_UNCONNECTED, RADIANT_LIGHT_MAIN, RADIANT_LIGHT_SECONDARY,
	};
	const int n = ARRAY_SIZE(edge_log);

	for (size_t r = 0; r < ARRAY_SIZE(roles); r++) {
		unsigned int held = 0u;

		for (int press = 0; press < n; press++) {
			int asked = -1;
			bool holds = false;

			role_setup(roles[r]);
			for (int i = 0; i < n; i++) {
				int asks = frame_asks(edge_log[i]);

				edge_frame(roles[r], edge_log[i]);
				if (asks >= 0 && asks != asked) {
					holds = false;
				}
				if (holds) {
					held++;
				}
				asked = asks >= 0 ? asks : asked;
				zassert_equal(lm.mode, holds ? RADIANT_LIGHT_MODE_BEACON : asked,
					      "role %d press %d frame %d: mode %u", roles[r], press, i,
					      lm.mode);
				zassert_equal(lm.seq, edge_log[i][3], "confirmed");
				zassert_equal(lm.event_left, RADIANT_LIGHT_EVENT_REPEATS);
				if (i == press) {
					zassert_equal(radiant_light_master_set_local_mode(
							      &lm, RADIANT_LIGHT_MODE_BEACON), 0);
					holds = true;
				}
			}
		}
		zassert_true(held > 50u, "role %d: %u repeats held", roles[r], held);
	}
}

/* The secondary's log: a press during a run of repeats holds to its end, the
 * next mode ends it. */
ZTEST(radiant_light_master, test_local_mode_under_a_main_light)
{
	uint8_t seq = 0u;

	role_setup(RADIANT_LIGHT_SECONDARY);
	for (size_t r = 0; r < ARRAY_SIZE(edge_secondary_log); r++) {
		/* The light in that log dims; this one takes mode 4 for its 3. */
		uint8_t mode = edge_secondary_log[r].mode == 3u ? 4u : edge_secondary_log[r].mode;

		for (uint8_t i = 0u; i < edge_secondary_log[r].n; i++) {
			uint8_t b[8] = {0x02, 0x22, 0xF8, 0, 0x52, 0x10, 0, 0xFF};

			b[3] = (uint8_t)(seq++ / 2u); /* each is heard about twice */
			b[6] = (uint8_t)((mode << 2) | 2u);
			zassert_equal(radiant_light_master_rx_shared(&lm, b), 0);
			zassert_equal(lm.mode, i < 2u ? mode : 6u, "run %zu frame %u", r, i);
			if (i == 1u) {
				zassert_equal(radiant_light_master_set_local_mode(&lm, 6u), 0);
			}
		}
	}
}

/* What a Garmin main passed its secondary (varia-c2, 2026-11-25), raw. */
ZTEST(radiant_light_master, test_local_mode_garmin_main_frames)
{
	static const uint8_t on[8] = {0x02, 0x22, 0x28, 0x81, 0x04, 0x10, 0x12, 0xFF};
	static const uint8_t off[8] = {0x02, 0x22, 0xF8, 0x83, 0x04, 0x10, 0x01, 0xFF};
	static const uint8_t off_all[8] = {0x00, 0x22, 0xF8, 0x84, 0x04, 0x10, 0x01, 0xFF};

	role_setup(RADIANT_LIGHT_SECONDARY);
	zassert_equal(radiant_light_master_rx_shared(&lm, on), 0);
	zassert_equal(lm.mode, 4u);
	zassert_equal(radiant_light_master_set_local_mode(&lm, 7u), 0);
	zassert_equal(radiant_light_master_rx_shared(&lm, on), 0, "the second copy");
	zassert_equal(lm.mode, 7u);
	zassert_equal(radiant_light_master_rx_shared(&lm, off), 0);
	zassert_equal(lm.mode, 0u);
	/* Off to every light repeats the off: a press after it holds. */
	zassert_equal(radiant_light_master_set_local_mode(&lm, 7u), 0);
	for (int i = 0; i < 5; i++) {
		zassert_equal(radiant_light_master_rx_shared(&lm, off_all), 0);
		zassert_equal(lm.mode, 7u);
	}
	zassert_equal(radiant_light_master_rx_shared(&lm, on), 0);
	zassert_equal(lm.mode, 4u);
}

/* The mode the controller had before the press, picked again there: the
 * same bytes as a repeat but for the number, so the press holds. Another mode
 * first, and it is taken; off too, unless off was what was asked last. */
ZTEST(radiant_light_master, test_local_mode_same_choice_is_a_repeat)
{
	init_tail(&lm);
	set_mode_cmd(&lm, 0u, 4u);
	zassert_equal(radiant_light_master_set_local_mode(&lm, 7u), 0);
	set_mode_cmd(&lm, 0u, 4u);
	zassert_equal(lm.mode, 7u, "the known limit");
	edge_frame(RADIANT_LIGHT_UNCONNECTED, edge_off_all);
	zassert_equal(lm.mode, 0u);
	set_mode_cmd(&lm, 0u, 4u);
	zassert_equal(lm.mode, 4u);

	/* Off, a press, off again: held too, until a lit mode was asked. */
	edge_frame(RADIANT_LIGHT_UNCONNECTED, edge_off_all);
	zassert_equal(radiant_light_master_set_local_mode(&lm, 7u), 0);
	edge_frame(RADIANT_LIGHT_UNCONNECTED, edge_off_all);
	zassert_equal(lm.mode, 7u, "the known limit");
	set_mode_cmd(&lm, 0u, 4u);
	zassert_equal(lm.mode, 4u);
	edge_frame(RADIANT_LIGHT_UNCONNECTED, edge_off_all);
	zassert_equal(lm.mode, 0u);
}

/* This light only, at the mode's own intensity, reported on page 1 with the
 * light's own number, in the network's phase. */
ZTEST(radiant_light_master, test_local_mode_is_this_light_only)
{
	struct radiant_profile_light_state s;
	uint8_t b[8];
	bool    acked;

	init_tail(&lm);
	zassert_equal(radiant_light_master_set_local_mode(NULL, 1u), -EINVAL);
	zassert_equal(radiant_light_master_set_local_mode(&lm, 3u), -ENOTSUP);
	zassert_equal(applied, 0u);
	connect_main(&lm, 1u);
	settings(b, 1u, 0u, 0x30u, 1u, 30u);
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(lm.intensity, 30u);
	for (int i = 0; i < 3; i++) {
		radiant_light_master_tick(&lm);
	}
	while (lm.event_left > 0u) {
		(void)next_page(&lm, b);
	}
	/* The mode it already had: back to its own intensity. */
	zassert_equal(radiant_light_master_set_local_mode(&lm, 1u), 0);
	zassert_equal(applied_intensity, 100u);
	zassert_equal(radiant_light_master_set_local_mode(&lm, 6u), 0);
	zassert_equal(applied_mode, 6u);
	zassert_equal(net_count(&lm), 3u, "in a network: the phase runs on");
	for (int i = 0; i < 3; i++) {
		zassert_equal(next_page(&lm, b), 1u, "an event");
		zassert_equal(radiant_profile_light_decode_state(b, &s), 0);
		zassert_equal(s.mode, 6u);
		zassert_equal(s.intensity, 100u);
		zassert_equal(s.seq, 0x62u, "the second press");
	}
	for (int i = 0; i < 20; i++) {
		zassert_equal(radiant_light_master_next_shared(&lm, b, &acked), 0);
		zassert_not_equal(b[1], RADIANT_PROFILE_LIGHT_PAGE_SETTINGS, "forwarded");
	}
}

/* Page 1's number after a press, as the Varias count: 0x60-0x7F, one more
 * each time, and never the number that was there. A command, a repeat too,
 * puts its own number back. */
ZTEST(radiant_light_master, test_local_mode_counts_presses)
{
	uint8_t b[8];

	init_tail(&lm);
	for (uint32_t i = 1u; i <= 70u; i++) {
		zassert_equal(radiant_light_master_set_local_mode(&lm, (i & 1u) ? 6u : 7u), 0);
		zassert_equal(lm.seq, 0x60u | (i & 0x1Fu), "press %u: 0x%02x", i, lm.seq);
	}
	/* 70 presses: the next would be 0x67. */
	settings(b, 0u, 0u, 0x10u, 4u, 0xFFu);
	b[3] = 0x67u;
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(lm.seq, 0x67u);
	zassert_equal(radiant_light_master_set_local_mode(&lm, 7u), 0);
	zassert_equal(lm.seq, 0x68u, "not the command's own number");
	/* A repeat is confirmed though the press holds. */
	b[3] = 0x91u;
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(lm.mode, 7u);
	zassert_equal(lm.seq, 0x91u);
	zassert_equal(radiant_light_master_set_local_mode(&lm, 6u), 0);
	zassert_equal(lm.seq, 0x69u);
}

/* What ends the hold, and what does not. */
ZTEST(radiant_light_master, test_local_mode_other_commands)
{
	struct radiant_light_master_cfg c = tail_cfg();
	uint8_t b[8];

	c.sync_brake = true;
	c.auto_intensity = true;
	zassert_equal(radiant_light_master_init(&lm, &c), 0);
	settings(b, 0u, 0u, 0x32u, 1u, 30u); /* mode 1 at 30 %, auto on */
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_true(lm.auto_on);
	zassert_equal(radiant_light_master_set_local_mode(&lm, 6u), 0);
	zassert_false(lm.auto_on);
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(lm.mode, 6u);
	zassert_equal(lm.intensity, 100u, "a repeat changes nothing of it");
	zassert_false(lm.auto_on);
	/* Its brake setting is obeyed all the same. */
	b[5] = 0x36u;
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(lm.mode, 6u);
	zassert_equal(radiant_light_master_overrides(&lm), BIT(RADIANT_LIGHT_OVR_BRAKE));
	/* An intensity alone is new and is followed; the mode still holds. */
	settings(b, 0u, 0u, 0x30u, 0u, 70u);
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(lm.mode, 6u);
	zassert_equal(lm.intensity, 70u);
	settings(b, 0u, 0u, 0x10u, 1u, 0xFFu);
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(lm.mode, 6u, "mode 1 again");
	/* The same mode at another intensity is new as a whole. */
	settings(b, 0u, 0u, 0x30u, 1u, 40u);
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(lm.mode, 1u);
	zassert_equal(lm.intensity, 40u);

	/* A mode this light lacks is not followed, but what was asked before
	 * it is new after it. */
	zassert_equal(radiant_light_master_set_local_mode(&lm, 6u), 0);
	settings(b, 0u, 0u, 0x10u, 3u, 0xFFu);
	zassert_equal(radiant_light_master_rx(&lm, b), -ENOTSUP);
	zassert_equal(lm.mode, 6u);
	settings(b, 0u, 0u, 0x10u, 1u, 0xFFu);
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(lm.mode, 1u);
	/* Another type's command says nothing about this light. */
	zassert_equal(radiant_light_master_set_local_mode(&lm, 6u), 0);
	settings(b, 0u, 0u, 0x10u, 7u, 0xFFu);
	b[2] = 0u;
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	settings(b, 0u, 0u, 0x10u, 1u, 0xFFu);
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(lm.mode, 6u);
}

/* A Connect sent again to a connected light repeats its state; one after the
 * light left its network is a new command, as is the first ever. */
ZTEST(radiant_light_master, test_local_mode_and_connect)
{
	init_tail(&lm);
	zassert_equal(radiant_light_master_set_local_mode(&lm, 7u), 0);
	connect_main(&lm, 1u); /* state 3: steady */
	zassert_equal(lm.mode, 1u, "the first command counts");
	zassert_equal(radiant_light_master_set_local_mode(&lm, 7u), 0);
	connect_main(&lm, 1u);
	zassert_equal(lm.mode, 7u);
	connect_main(&lm, 2u); /* the network grows: the same state */
	zassert_equal(lm.mode, 7u);
	radiant_light_master_leave(&lm);
	for (uint32_t i = 0u; i <= RADIANT_LIGHT_DISCONNECT_REPEATS; i++) {
		uint8_t b[8];
		bool acked;

		(void)radiant_light_master_next_shared(&lm, b, &acked);
	}
	zassert_equal(lm.mode, 7u);
	connect_main(&lm, 1u);
	zassert_equal(lm.mode, 1u);
}

/* Another controller connects a light that stayed connected: its first command
 * is new, though it asks for what the one before it asked. The same
 * controller connecting again changes nothing. */
ZTEST(radiant_light_master, test_local_mode_and_a_new_controller)
{
	uint8_t con[8];
	uint8_t b[8];

	init_tail(&lm);
	connect_main(&lm, 1u); /* state 3: steady */
	settings(b, 1u, 0u, 0x10u, 4u, 0xFFu);
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(radiant_light_master_set_local_mode(&lm, 7u), 0);
	memcpy(con, edge_connect_main, 8u);
	con[2] = 1u;
	con[4] = (uint8_t)(con[4] & ~0x18u); /* state 0: keep */
	zassert_equal(radiant_light_master_rx(&lm, con), 0);
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(lm.mode, 7u, "the same controller: a repeat");

	con[3]++;
	zassert_equal(radiant_light_master_rx(&lm, con), 0);
	zassert_equal(lm.mode, 7u, "a Connect alone asks for nothing");
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
	zassert_equal(lm.mode, 4u, "a new controller's first command");

	/* The Connect's own state counts too. */
	con[4] |= 0x18u;
	zassert_equal(radiant_light_master_rx(&lm, con), 0);
	zassert_equal(lm.mode, 1u);
	zassert_equal(radiant_light_master_set_local_mode(&lm, 7u), 0);
	zassert_equal(radiant_light_master_rx(&lm, con), 0);
	zassert_equal(lm.mode, 7u);
	con[3]++;
	zassert_equal(radiant_light_master_rx(&lm, con), 0);
	zassert_equal(lm.mode, 1u);
}

/* Before the light switches off: a main tells its secondaries, a secondary
 * goes at once, a light on its own has nothing to do, and a second call does
 * not cut the Disconnects short. */
ZTEST(radiant_light_master, test_leave)
{
	struct radiant_light_action_args a;
	uint8_t b[8];
	bool    acked;

	init_tail(&lm);
	radiant_light_master_leave(NULL);
	radiant_light_master_leave(&lm);
	zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_NONE);

	connect_main(&lm, 2u);
	(void)radiant_light_master_action(&lm, &a);
	radiant_light_master_leave(&lm);
	radiant_light_master_leave(&lm);
	for (uint32_t i = 0u; i < RADIANT_LIGHT_DISCONNECT_REPEATS; i++) {
		zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_NONE);
		zassert_equal(radiant_light_master_next_shared(&lm, b, &acked), 0);
		zassert_equal(b[1], RADIANT_PROFILE_LIGHT_PAGE_DISCONNECT);
	}
	zassert_equal(radiant_light_master_next_shared(&lm, b, &acked), -EAGAIN);
	zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_CLOSE_SHARED);

	role_setup(RADIANT_LIGHT_SECONDARY);
	(void)radiant_light_master_action(&lm, &a);
	radiant_light_master_leave(&lm);
	zassert_equal(radiant_light_master_action(&lm, &a), RADIANT_LIGHT_ACT_CLOSE_SHARED);
	zassert_equal(lm.role, RADIANT_LIGHT_UNCONNECTED);
}

/* ── A command for every light, repeated to a light that missed it ────── */

/* A main (lm) and its secondaries lm2 (index 2) and lm3 (index 3) on the shared
 * channel, message by message. A secondary answers a frame addressed to it with
 * the page it loaded after the frame before. */
static struct radiant_light_master *const rep_sec[2] = {&lm2, &lm3};
static uint8_t rep_reply[2][8];
static bool rep_deaf[2];         /* hears nothing, so answers nothing */
static bool rep_no_settings[2];  /* loses every Light Settings only */
static bool rep_mute[2];         /* hears, but the main loses its answers */
static bool rep_reply_first;     /* the reply before the main's EVENT_TX */
static int rep_copies[2];        /* Light Settings addressed to each */
static uint8_t rep_last[8];      /* the last of them */

static void rep_msg(void)
{
	uint8_t reply[8];
	bool acked;
	int from = -1;

	for (int i = 0; i < 2; i++) {
		bool mine = net_body[0] == rep_sec[i]->index;
		bool set = net_body[1] == RADIANT_PROFILE_LIGHT_PAGE_SETTINGS;

		if (mine && set) {
			rep_copies[i]++;
			memcpy(rep_last, net_body, 8u);
		}
		if (rep_deaf[i] || !(mine || net_body[0] == 0u)) {
			continue;
		}
		if (mine) {
			from = rep_mute[i] ? -1 : i;
			memcpy(reply, rep_reply[i], 8u);
		}
		if (!(set && rep_no_settings[i])) {
			(void)radiant_light_master_rx_shared(rep_sec[i], net_body);
		}
		zassert_equal(radiant_light_master_next_shared(rep_sec[i], rep_reply[i], &acked), 0);
	}
	if (from >= 0 && rep_reply_first) {
		(void)radiant_light_master_rx_shared(&lm, reply);
	}
	zassert_equal(radiant_light_master_next_shared(&lm, net_body, &acked), 0);
	if (from >= 0 && !rep_reply_first) {
		(void)radiant_light_master_rx_shared(&lm, reply);
	}
}

static void rep_run(int msgs)
{
	for (int i = 0; i < msgs; i++) {
		rep_msg();
	}
}

/* Both secondaries joined under controller `cid`; `settled`: and heard. */
static void rep_start(uint8_t cid, bool settled)
{
	struct radiant_light_action_args a;
	uint8_t c[8];
	bool acked;

	init_tail(&lm);
	memcpy(c, edge_connect_main, 8u);
	c[2] = 2u;
	c[3] = cid;
	zassert_equal(radiant_light_master_rx(&lm, c), 0);
	(void)radiant_light_master_action(&lm, &a);
	for (int i = 0; i < 2; i++) {
		init_tail(rep_sec[i]);
		memcpy(c, edge_connect_sec, 8u);
		c[1] = (uint8_t)(2 + i);
		c[3] = cid;
		zassert_equal(radiant_light_master_rx(rep_sec[i], c), 0);
		zassert_equal(radiant_light_master_next_shared(rep_sec[i], rep_reply[i], &acked), 0);
		rep_deaf[i] = false;
		rep_no_settings[i] = false;
		rep_mute[i] = false;
	}
	rep_reply_first = false;
	net_open(&lm);
	rep_run(settled ? 12 : 0);
	rep_copies[0] = rep_copies[1] = 0;
}

static void rep_cmd(uint8_t index, uint8_t seq, uint8_t byte5, uint8_t mode)
{
	uint8_t b[8];

	settings(b, index, 0u, byte5, mode, 0xFFu);
	b[2] = 0xF0u; /* any light type */
	b[3] = seq;
	zassert_equal(radiant_light_master_rx(&lm, b), 0);
}

/* Both first copies lost to light 3: it gets the command once more, under its
 * own index and the same number, and no more once its page 1 shows it. Light 2
 * heard them and gets none. */
ZTEST(radiant_light_master, test_lost_forward_is_repeated_until_shown)
{
	for (int k = 0; k < 2; k++) {
		rep_start(4u, true);
		rep_reply_first = k == 1;
		rep_cmd(0u, 10u, 0x10u, 6u);
		rep_no_settings[1] = true;
		rep_run(3);
		rep_no_settings[1] = false;
		zassert_equal(lm2.mode, 6u);
		zassert_equal(lm3.mode, 1u, "setup: missed");
		rep_run(16);
		zassert_equal(lm3.mode, 6u, "order %d", k);
		zassert_equal(lm3.seq, 10u);
		zassert_equal(rep_last[3], 10u);
		rep_run(100);
		zassert_equal(rep_copies[0], 0, "order %d: %d to light 2", k, rep_copies[0]);
		zassert_equal(rep_copies[1], 1, "order %d: %d to light 3", k, rep_copies[1]);
	}
}

/* The bench's case (2026-12-29): the command comes before the secondary found the
 * shared channel. Within 20 s it still gets it; one that joins later does not. */
ZTEST(radiant_light_master, test_command_before_the_secondary_answers)
{
	rep_start(4u, false);
	rep_deaf[1] = true;
	rep_cmd(0u, 10u, 0x10u, 6u);
	rep_run(120);
	zassert_equal(rep_copies[1], 0, "nothing is repeated to a light that is not there");
	rep_deaf[1] = false;
	rep_run(20);
	zassert_equal(lm3.mode, 6u);

	rep_start(4u, false);
	rep_deaf[1] = true;
	rep_cmd(0u, 10u, 0x10u, 6u);
	rep_run((int)RADIANT_LIGHT_REPEAT_MSGS + 8);
	rep_deaf[1] = false;
	rep_run(60);
	zassert_equal(rep_copies[1], 0, "an old command");
	zassert_equal(lm3.mode, 1u);
}

/* A light that never shows it (no such mode, or the frame always lost) gets
 * RADIANT_LIGHT_REPEAT_TRIES copies, and the marker is never more than a message
 * late. */
ZTEST(radiant_light_master, test_repeats_are_bounded_and_the_marker_keeps_time)
{
	struct radiant_light_phase ph;
	int since = 0;

	rep_start(4u, true);
	rep_no_settings[1] = true;
	rep_cmd(0u, 10u, 0x10u, 6u);
	rep_run(4);
	while (radiant_light_phase_decode(net_body, &ph) != 0) {
		rep_msg();
	}
	for (int i = 0; i < 200; i++) {
		rep_msg();
		since++;
		if (radiant_light_phase_decode(net_body, &ph) == 0) {
			zassert_equal(since, RADIANT_LIGHT_PHASE_EVERY, "message %d", i);
			since = 0;
		}
	}
	zassert_equal(rep_copies[1], RADIANT_LIGHT_REPEAT_TRIES);
	zassert_equal(rep_copies[0], 0);
	zassert_true(lm.sec[1].heard, "it is still polled and relayed");
}

/* A newer command replaces the kept one: for every light, for one light (that
 * light only), and a forwarded Connect that sets a state. */
ZTEST(radiant_light_master, test_newer_command_ends_the_repeats)
{
	uint8_t c[8];

	rep_start(4u, true);
	rep_no_settings[0] = rep_no_settings[1] = true;
	rep_cmd(0u, 10u, 0x10u, 6u);
	rep_run(2);
	rep_cmd(0u, 11u, 0x10u, 7u);
	rep_run(3);
	rep_no_settings[0] = rep_no_settings[1] = false;
	for (int i = 0; i < 40; i++) {
		rep_msg();
		zassert_not_equal(lm2.mode, 6u, "message %d", i);
		zassert_not_equal(lm3.mode, 6u, "message %d", i);
	}
	zassert_equal(lm2.mode, 7u);
	zassert_equal(lm3.mode, 7u);

	/* Light 3 alone is then told mode 1; light 2 still gets the old one. */
	rep_no_settings[0] = rep_no_settings[1] = true;
	rep_cmd(0u, 12u, 0x10u, 6u);
	rep_run(3);
	rep_no_settings[0] = rep_no_settings[1] = false;
	rep_cmd(3u, 13u, 0x10u, 1u);
	rep_run(40);
	zassert_equal(lm2.mode, 6u);
	zassert_equal(lm3.mode, 1u);
	zassert_equal(lm3.seq, 13u);

	rep_no_settings[1] = true;
	rep_cmd(0u, 14u, 0x10u, 7u);
	rep_run(3);
	rep_no_settings[1] = false;
	rep_copies[1] = 0;
	memcpy(c, edge_connect_sec, 8u);
	c[1] = 3u;
	c[4] = (uint8_t)((c[4] & (uint8_t)~0x18u) |
			 (RADIANT_PROFILE_LIGHT_CONNECT_STATE_OFF << 3));
	zassert_equal(radiant_light_master_rx(&lm, c), 0);
	rep_run(40);
	zassert_equal(rep_copies[1], 0);
}

/* A brake goes out at once, twice, while a mode is owed; it does not end the
 * mode's repeats, is not in them, and is not repeated itself. */
ZTEST(radiant_light_master, test_brake_goes_before_the_repeats)
{
	rep_start(4u, true);
	rep_no_settings[1] = true;
	rep_cmd(0u, 10u, B5(1u, 0u), 6u); /* mode and brake in one command */
	rep_run(3);
	for (int i = 0; i < 20 && !lm.sec[1].behind; i++) {
		rep_msg();
	}
	zassert_true(lm.sec[1].behind, "setup: a repeat is owed");
	rep_cmd(0u, 11u, B5(1u, 0u), 0u);
	for (int i = 0; i < 2; i++) {
		rep_msg();
		zassert_equal(net_body[0], 0u, "copy %d", i);
		zassert_equal(net_body[1], RADIANT_PROFILE_LIGHT_PAGE_SETTINGS);
		zassert_equal(net_body[3], 11u);
		zassert_equal(net_body[5], B5(1u, 0u));
	}
	rep_msg();
	rep_no_settings[1] = false;
	rep_run(30);
	zassert_equal(lm3.mode, 6u, "the mode still came");
	zassert_equal(rep_last[3], 10u);
	zassert_equal(rep_last[5], B5(0u, 0u), "without the brake");

	rep_start(4u, true);
	rep_no_settings[1] = true;
	rep_cmd(0u, 12u, B5(1u, 0u), 0u);
	rep_run(60);
	zassert_equal(rep_copies[1], 0, "a brake alone is not repeated");
}

/* The rider presses the light after the command it missed: the press stays. A
 * press the main knew of before the command is older, and the command wins.
 * Neither a controller ID nor a controller's own numbers in the range of the
 * presses are taken for one. */
ZTEST(radiant_light_master, test_press_ends_the_repeats)
{
	rep_start(4u, true);
	rep_no_settings[1] = true;
	rep_cmd(0u, 10u, 0x10u, 6u);
	rep_run(4);
	zassert_equal(radiant_light_master_set_local_mode(&lm3, 4u), 0);
	rep_run(12);
	rep_no_settings[1] = false;
	rep_copies[1] = 0;
	rep_run(60);
	zassert_equal(lm3.mode, 4u, "switched back");
	zassert_equal(rep_copies[1], 0);

	/* The next command is lost too, and is newer than that press. */
	rep_no_settings[1] = true;
	rep_cmd(0u, 11u, 0x10u, 7u);
	rep_run(4);
	rep_no_settings[1] = false;
	rep_run(20);
	zassert_equal(lm3.mode, 7u);

	/* Controller ID 0x64; it answers only after the command. */
	rep_start(0x64u, true);
	rep_deaf[1] = true;
	rep_run(60);
	rep_cmd(0u, 0x70u, 0x10u, 6u);
	rep_run(10);
	rep_deaf[1] = false;
	rep_run(20);
	zassert_equal(lm3.mode, 6u);

	/* 0x71 came but had not been shown when 0x72 was given, and that was
	 * lost: 0x71 is no press. */
	rep_cmd(0u, 0x71u, 0x10u, 7u);
	rep_run(3);
	zassert_equal(lm3.mode, 7u);
	rep_no_settings[1] = true;
	rep_cmd(0u, 0x72u, 0x10u, 6u);
	rep_run(3);
	rep_no_settings[1] = false;
	rep_run(20);
	zassert_equal(lm3.mode, 6u);
}

/* Every number a press can have (not one the main remembers), 1 to 32 below a command the light missed, with
 * the light heard throughout and after a gap that ends its relay. The command
 * before was shown; its number is never the press's. */
ZTEST(radiant_light_master, test_press_holds_at_every_number)
{
	for (unsigned int k = 0u; k < 2u * 32u * 32u; k++) {
		bool gap = (k & 1u) != 0u;
		uint8_t press = (uint8_t)(RADIANT_LIGHT_LOCAL_SEQ + (k >> 1) % 32u);
		uint8_t below = (uint8_t)(1u + (k >> 6));
		uint8_t cmd = (uint8_t)(press + below);

		rep_start(4u, true);
		rep_cmd(0u, (uint8_t)(cmd - (below == 1u ? 2u : 1u)), 0x10u, 7u);
		rep_run(14);
		rep_no_settings[1] = true;
		rep_cmd(0u, cmd, 0x10u, 6u);
		rep_run(3);
		if (gap) {
			rep_deaf[1] = true;
			rep_run(40);
			zassert_false(lm.sec[1].heard, "setup: gone");
			rep_deaf[1] = false;
		}
		lm3.local_seq = (uint8_t)((press - 1u) & RADIANT_LIGHT_LOCAL_SEQ_MASK);
		zassert_equal(radiant_light_master_set_local_mode(&lm3, 4u), 0);
		zassert_equal(lm3.seq, press, "setup");
		rep_run(12);
		zassert_true(lm.sec[1].heard);
		rep_no_settings[1] = false;
		rep_copies[1] = 0;
		rep_run(60);
		zassert_equal(lm3.mode, 4u, "press 0x%02x, command 0x%02x, gap %d", press, cmd, gap);
		zassert_equal(rep_copies[1], 0);
	}
}

/* Which older numbers still mean "missed": all in the range of the presses. */
ZTEST(radiant_light_master, test_numbers_from_before_the_command)
{
	/* The light got 0x71, the main has not heard that, 0x72 was lost. Once with
	 * the light heard before, once never. */
	for (int settled = 0; settled < 2; settled++) {
		rep_start(4u, settled != 0);
		rep_mute[1] = true;
		rep_cmd(0u, 0x71u, 0x10u, 7u);
		rep_run(3);
		rep_no_settings[1] = true;
		/* One for light 2 alone does not count for light 3. */
		rep_cmd(2u, 0x79u, 0x10u, 1u);
		rep_run(2);
		rep_cmd(0u, 0x72u, 0x10u, 6u);
		rep_run(12);
		zassert_equal(lm3.seq, 0x71u);
		rep_mute[1] = rep_no_settings[1] = false;
		rep_run(20);
		zassert_equal(lm3.mode, 6u, "settled %d", settled);

		/* The same, but pressed before the main heard it. */
		rep_start(4u, settled != 0);
		rep_mute[1] = rep_no_settings[1] = true;
		rep_cmd(0u, 0x72u, 0x10u, 6u);
		rep_run(12);
		zassert_equal(radiant_light_master_set_local_mode(&lm3, 4u), 0);
		rep_run(12);
		rep_mute[1] = rep_no_settings[1] = false;
		rep_run(60);
		zassert_equal(lm3.mode, 4u, "settled %d", settled);
		zassert_equal(rep_copies[1], 0);
	}

	/* Three in quick succession, the main hearing the light only after them;
	 * bit i of `got`: the light received number i. */
	for (unsigned int got = 0u; got < 8u; got++) {
		static const uint8_t mode[3] = {7u, 1u, 6u};

		rep_start(4u, true);
		rep_mute[1] = true;
		for (unsigned int i = 0u; i < 3u; i++) {
			rep_no_settings[1] = (got & (1u << i)) == 0u;
			rep_cmd(0u, (uint8_t)(0x71u + i), 0x10u, mode[i]);
			rep_run(3);
		}
		rep_mute[1] = rep_no_settings[1] = false;
		rep_copies[1] = 0;
		rep_run(60);
		/* The first alone came: older than the main can tell from a
		 * press, so no repeat. */
		zassert_equal(lm3.mode, got == 1u ? 7u : 6u, "got %u", got);
		zassert_equal(rep_copies[1], got == 1u || got >= 4u ? 0 : 1, "got %u", got);
	}

	/* A brake for every light came after the mode that was lost: still behind. */
	rep_start(4u, true);
	rep_no_settings[1] = true;
	rep_cmd(0u, 0x71u, 0x10u, 6u);
	rep_run(3);
	rep_no_settings[1] = false;
	rep_cmd(0u, 0x72u, B5(1u, 0u), 0u);
	rep_run(2);
	zassert_equal(lm3.seq, 0x72u, "setup: the brake came");
	rep_run(30);
	zassert_equal(lm3.mode, 6u);
}

/* A brake for one light ends the repeats for it: its page 1 goes on showing the
 * number the controller waits for. The other light still gets the mode. */
ZTEST(radiant_light_master, test_brake_for_one_light_keeps_its_number)
{
	rep_start(4u, true);
	rep_no_settings[0] = rep_no_settings[1] = true;
	rep_cmd(0u, 10u, 0x10u, 6u);
	rep_run(3);
	rep_no_settings[0] = rep_no_settings[1] = false;
	zassert_equal(lm3.seq, 4u, "setup: missed");
	rep_cmd(3u, 11u, B5(1u, 0u), 0u);
	for (int i = 0; i < 60; i++) {
		rep_msg();
		zassert_not_equal(lm3.seq, 10u, "message %d", i);
	}
	zassert_equal(lm3.seq, 11u);
	zassert_equal(lm2.mode, 6u);
}

ZTEST_SUITE(radiant_light_master, NULL, NULL, NULL, NULL, NULL);
