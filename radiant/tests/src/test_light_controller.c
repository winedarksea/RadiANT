/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_light_controller.c - the ANT+ Bike Lights controller for one light
 * (radiant_light_controller), against the light side of this repo
 * (radiant_light_master) and alone for the retry and timing edges.
 */

#include <zephyr/ztest.h>

#include <errno.h>
#include <string.h>

#include <radiant/radiant_light_controller.h>
#include <radiant/radiant_light_master.h>

#define DEV 25738u
#define TT  0x75u
#define CID 4u
#define MSG_MS 125u /* 4084 counts, ~8 Hz */

static struct radiant_light_ctrl ctl;
static struct radiant_light_master light;
static unsigned int n_done;
static enum radiant_light_ctrl_cmd last_cmd;
static enum radiant_light_ctrl_result last_result;

static void on_done(void *ctx, enum radiant_light_ctrl_cmd cmd,
		    enum radiant_light_ctrl_result r)
{
	(void)ctx;
	n_done++;
	last_cmd = cmd;
	last_result = r;
}

static void init_ctl(uint32_t now)
{
	struct radiant_light_ctrl_cfg cfg = {
		.controller_id = CID,
		.done = on_done,
	};

	n_done = 0u;
	zassert_equal(radiant_light_ctrl_init(&ctl, &cfg, now), 0);
	zassert_equal(radiant_light_ctrl_set_light(&ctl, DEV, TT), 0);
}

/* The light's page 1 heard (sequence 0xFF: no command yet): a command
 * needs it first (radiant_light_ctrl_settings(): -EAGAIN before). */
static void hear_light(uint32_t now)
{
	struct radiant_profile_light_state st;
	uint8_t b[8];

	memset(&st, 0, sizeof(st));
	st.light_type = RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT;
	st.battery = RADIANT_PROFILE_LIGHT_BATTERY_GOOD;
	st.seq = RADIANT_PROFILE_LIGHT_SEQ_UNINIT;
	st.intensity = 0xFFu;
	st.beam_focus = 0xFFu;
	zassert_equal(radiant_profile_light_encode_state(&st, b), 0);
	radiant_light_ctrl_rx(&ctl, b, now);
}

static void init_light_sync(bool group_sync)
{
	struct radiant_light_master_cfg c;

	memset(&c, 0, sizeof(c));
	c.light_type = RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT;
	c.std_modes = RADIANT_PROFILE_LIGHT_MODE_BIT(1) | RADIANT_PROFILE_LIGHT_MODE_BIT(6) |
		      RADIANT_PROFILE_LIGHT_MODE_BIT(7);
	c.beacon_modes = true;
	c.battery_capacity = 0xFFu;
	c.battery = RADIANT_PROFILE_LIGHT_BATTERY_GOOD;
	c.id.manufacturer_id = 255u;
	c.id.model_number = 1u;
	c.device_number = DEV;
	c.trans_type = TT;
	c.group_sync = group_sync;
	if (group_sync) {
		c.initial_mode = 6u; /* mode 0 takes no part in group sync */
	}
	zassert_equal(radiant_light_master_init(&light, &c), 0);
}

static void init_light(void)
{
	init_light_sync(false);
}

/* One channel period: the controller may send (the light hears it, the
 * transfer completes), then the light broadcasts and the controller hears
 * it. Returns the page the light sent. */
static uint8_t period(uint32_t *now, bool deliver)
{
	uint8_t body[8];

	if (radiant_light_ctrl_next(&ctl, *now, body) == 1) {
		if (deliver) {
			(void)radiant_light_master_rx(&light, body);
		}
		radiant_light_ctrl_tx_result(&ctl, deliver, *now);
	}
	radiant_light_master_next(&light, body);
	radiant_light_ctrl_rx(&ctl, body, *now);
	*now += MSG_MS;
	return body[0];
}

static int run_until_done(uint32_t *now, int max)
{
	unsigned int before = n_done;

	for (int i = 0; i < max; i++) {
		period(now, true);
		if (n_done != before) {
			return i + 1;
		}
	}
	return -1;
}

static struct radiant_profile_light_settings mode_cmd(uint8_t mode)
{
	struct radiant_profile_light_settings s;

	memset(&s, 0, sizeof(s));
	s.light_index = 0u;
	s.light_type = 0xFu; /* any */
	s.beam = 2u;         /* low */
	s.mode = mode;
	s.adjustment = 0xFFu;
	return s;
}

/* Connect, a mode, off, Disconnect against radiant_light_master: each is
 * confirmed by the light's page 1 within 2 s (16 messages). */
ZTEST(radiant_light_ctrl, test_session_against_our_light)
{
	struct radiant_profile_light_settings s;
	uint32_t now = 1000u;
	int n;

	init_light();
	init_ctl(now);
	zassert_equal(radiant_light_ctrl_connect(&ctl, 0u), -EAGAIN, "page 1 first");
	period(&now, true);
	zassert_equal(radiant_light_ctrl_connect(&ctl, RADIANT_PROFILE_LIGHT_CONNECT_STATE_KEEP),
		      0);
	zassert_equal(ctl.body[4] >> 5, RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT,
		      "the light's own type");
	n = run_until_done(&now, 16);
	zassert_true(n > 0, "connect never confirmed");
	zassert_equal(last_cmd, RADIANT_LIGHT_CTRL_CONNECT);
	zassert_equal(last_result, RADIANT_LIGHT_CTRL_OK);
	zassert_true(ctl.connected);
	zassert_equal(light.role, RADIANT_LIGHT_MAIN);

	s = mode_cmd(6u);
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), -EBUSY);
	n = run_until_done(&now, 16);
	zassert_true(n > 0 && last_result == RADIANT_LIGHT_CTRL_OK, "mode: %d", n);
	zassert_equal(light.mode, 6u);
	zassert_equal(ctl.state.mode, 6u);

	s = mode_cmd(0u);
	s.beam = RADIANT_PROFILE_LIGHT_BEAM_OFF;
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	n = run_until_done(&now, 16);
	zassert_true(n > 0 && last_result == RADIANT_LIGHT_CTRL_OK, "off: %d", n);
	zassert_equal(light.mode, 0u);

	zassert_equal(radiant_light_ctrl_disconnect(&ctl), 0);
	n = run_until_done(&now, 16);
	zassert_true(n > 0 && last_result == RADIANT_LIGHT_CTRL_OK, "disconnect: %d", n);
	zassert_equal(last_cmd, RADIANT_LIGHT_CTRL_DISCONNECT);
	zassert_false(ctl.connected);
	zassert_equal(light.role, RADIANT_LIGHT_UNCONNECTED);
}

/* A Light Settings command needs no Connect (5.6). */
ZTEST(radiant_light_ctrl, test_settings_without_connect)
{
	struct radiant_profile_light_settings s = mode_cmd(7u);
	uint32_t now = 0u;

	init_light();
	init_ctl(now);
	hear_light(now);
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	zassert_true(run_until_done(&now, 16) > 0);
	zassert_equal(last_result, RADIANT_LIGHT_CTRL_OK);
	zassert_equal(light.mode, 7u);
	zassert_false(ctl.connected, "no keep-alive owed");
}

/* Group sync off and on again (page 0xFA) to a connected RadiANT main
 * light: index 1, confirmed by page 1's echo of its sequence number, and
 * the light's group role follows. */
ZTEST(radiant_light_ctrl, test_group_sync_against_our_light)
{
	uint32_t now = 1000u;
	int n;

	init_light_sync(true);
	init_ctl(now);
	period(&now, true);
	zassert_equal(radiant_light_ctrl_connect(&ctl, RADIANT_PROFILE_LIGHT_CONNECT_STATE_KEEP),
		      0);
	zassert_true(run_until_done(&now, 16) > 0 && last_result == RADIANT_LIGHT_CTRL_OK);
	zassert_equal(radiant_light_master_group_role(&light), RADIANT_LIGHT_SYNC_LEAD);

	zassert_equal(radiant_light_ctrl_group_sync(&ctl, false), 0);
	zassert_equal(radiant_light_ctrl_group_sync(&ctl, true), -EBUSY);
	zassert_equal(ctl.body[0], RADIANT_LIGHT_PAGE_GROUP_CMD);
	zassert_equal(ctl.body[1], RADIANT_PROFILE_LIGHT_INDEX_MAIN, "the whole network");
	zassert_equal(ctl.body[4], ctl.seq);
	zassert_equal(ctl.body[5], 0u, "off");
	zassert_not_equal(ctl.seq, ctl.state.seq, "never the number page 1 shows");
	n = run_until_done(&now, 16);
	zassert_true(n > 0, "off never confirmed");
	zassert_equal(last_cmd, RADIANT_LIGHT_CTRL_GROUP_SYNC);
	zassert_equal(last_result, RADIANT_LIGHT_CTRL_OK);
	zassert_equal(radiant_light_master_group_role(&light), RADIANT_LIGHT_SYNC_OFF);
	zassert_equal(light.mode, 6u, "the light kept its mode");

	zassert_equal(radiant_light_ctrl_group_sync(&ctl, true), 0);
	zassert_equal(ctl.body[5], RADIANT_LIGHT_GROUP_CMD_ON);
	n = run_until_done(&now, 16);
	zassert_true(n > 0 && last_result == RADIANT_LIGHT_CTRL_OK, "on: %d", n);
	zassert_equal(last_cmd, RADIANT_LIGHT_CTRL_GROUP_SYNC);
	zassert_equal(radiant_light_master_group_role(&light), RADIANT_LIGHT_SYNC_LEAD);
	zassert_true(ctl.connected, "still connected");
}

/* Without a Connect: index 0, which the light takes as its own. */
ZTEST(radiant_light_ctrl, test_group_sync_without_connect)
{
	uint32_t now = 0u;

	init_light_sync(true);
	init_ctl(now);
	hear_light(now);
	zassert_equal(radiant_light_ctrl_group_sync(&ctl, false), 0);
	zassert_equal(ctl.body[1], 0u);
	zassert_true(run_until_done(&now, 16) > 0);
	zassert_equal(last_result, RADIANT_LIGHT_CTRL_OK);
	zassert_equal(radiant_light_master_group_role(&light), RADIANT_LIGHT_SYNC_OFF);
	zassert_false(ctl.connected);
	zassert_equal(radiant_light_ctrl_group_sync(NULL, false), -EINVAL);
}

/* A light built without group sync ignores 0xFA and never echoes: FAILED
 * after cfg.tries sends, as any unconfirmed command. */
ZTEST(radiant_light_ctrl, test_group_sync_unknown_to_the_light)
{
	uint32_t now = 1000u;
	unsigned int sends = 0u;
	uint8_t b[8];

	init_light();
	init_ctl(now);
	period(&now, true);
	zassert_equal(radiant_light_ctrl_group_sync(&ctl, false), 0);
	for (int i = 0; i < 80 && n_done == 0u; i++) {
		if (radiant_light_ctrl_next(&ctl, now, b) == 1) {
			sends++;
			zassert_equal(b[0], RADIANT_LIGHT_PAGE_GROUP_CMD);
			zassert_equal(radiant_light_master_rx(&light, b), -ENOTSUP);
			radiant_light_ctrl_tx_result(&ctl, true, now);
		}
		radiant_light_master_next(&light, b);
		radiant_light_ctrl_rx(&ctl, b, now);
		now += MSG_MS;
	}
	zassert_equal(n_done, 1u, "never ended");
	zassert_equal(last_cmd, RADIANT_LIGHT_CTRL_GROUP_SYNC);
	zassert_equal(last_result, RADIANT_LIGHT_CTRL_FAILED);
	zassert_equal(sends, RADIANT_LIGHT_CTRL_TRIES);
	zassert_not_equal(light.seq, ctl.seq, "echoed");
	zassert_false(radiant_light_ctrl_busy(&ctl));
}

/* 5.4.1: a failed transfer goes again at once with the same bytes (the
 * same sequence number). */
ZTEST(radiant_light_ctrl, test_failed_transfer_is_resent_unchanged)
{
	struct radiant_profile_light_settings s = mode_cmd(6u);
	uint8_t a[8];
	uint8_t b[8];

	init_ctl(0u);
	hear_light(0u);
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	zassert_equal(radiant_light_ctrl_next(&ctl, 0u, a), 1);
	zassert_equal(radiant_light_ctrl_next(&ctl, 10u, b), 0, "one transfer at a time");
	radiant_light_ctrl_tx_result(&ctl, false, 20u);
	zassert_equal(radiant_light_ctrl_next(&ctl, 30u, b), 1);
	zassert_mem_equal(a, b, 8u);
	zassert_equal(ctl.sends, 2u);
}

/* Delivered but never echoed: sent again each confirm_ms, cfg.tries sends
 * in all, then FAILED; nothing more goes out. */
ZTEST(radiant_light_ctrl, test_unconfirmed_command_fails_after_its_tries)
{
	struct radiant_profile_light_settings s = mode_cmd(6u);
	uint8_t b[8];
	uint32_t t = 0u;
	unsigned int sends = 0u;

	init_ctl(t);
	hear_light(t);
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	for (; t < 20u * RADIANT_LIGHT_CTRL_CONFIRM_MS; t += 100u) {
		if (radiant_light_ctrl_next(&ctl, t, b) == 1) {
			sends++;
			radiant_light_ctrl_tx_result(&ctl, true, t);
		}
	}
	zassert_equal(sends, RADIANT_LIGHT_CTRL_TRIES);
	zassert_equal(n_done, 1u);
	zassert_equal(last_result, RADIANT_LIGHT_CTRL_FAILED);
	zassert_false(radiant_light_ctrl_busy(&ctl));
}

/* The resend waits exactly confirm_ms after the send, across a wrap of the
 * millisecond clock. */
ZTEST(radiant_light_ctrl, test_confirm_boundary_across_clock_wrap)
{
	struct radiant_profile_light_settings s = mode_cmd(6u);
	uint8_t b[8];
	uint32_t t0 = 0xFFFFFF00u;

	init_ctl(t0);
	hear_light(t0);
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	zassert_equal(radiant_light_ctrl_next(&ctl, t0, b), 1);
	radiant_light_ctrl_tx_result(&ctl, true, t0 + 5u);
	zassert_equal(radiant_light_ctrl_next(&ctl, t0 + RADIANT_LIGHT_CTRL_CONFIRM_MS - 1u, b),
		      0);
	zassert_equal(radiant_light_ctrl_next(&ctl, t0 + RADIANT_LIGHT_CTRL_CONFIRM_MS, b), 1);
}

/* A transfer whose event never comes counts as failed after confirm_ms. */
ZTEST(radiant_light_ctrl, test_lost_tx_event)
{
	struct radiant_profile_light_settings s = mode_cmd(6u);
	uint8_t b[8];

	init_ctl(0u);
	hear_light(0u);
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	zassert_equal(radiant_light_ctrl_next(&ctl, 0u, b), 1);
	zassert_equal(radiant_light_ctrl_next(&ctl, RADIANT_LIGHT_CTRL_CONFIRM_MS - 1u, b), 0);
	zassert_equal(radiant_light_ctrl_next(&ctl, RADIANT_LIGHT_CTRL_CONFIRM_MS, b), 1);
	zassert_equal(ctl.sends, 2u);
}

/* 5.2.4: connected and idle, page 18 with the light's channel ID once
 * keepalive_ms passed since the last frame, not before; a failed one is
 * tried again confirm_ms later, not at every call. */
ZTEST(radiant_light_ctrl, test_keepalive_timing)
{
	uint8_t b[8];
	uint16_t dev;
	uint8_t tt;
	uint32_t now = 0xFFFF0000u; /* wraps during the test */
	uint32_t t;

	init_light();
	init_ctl(now);
	period(&now, true);
	zassert_equal(radiant_light_ctrl_connect(&ctl, 0u), 0);
	zassert_true(run_until_done(&now, 16) > 0);
	t = ctl.last_tx;
	zassert_equal(radiant_light_ctrl_next(&ctl, t + RADIANT_LIGHT_CTRL_KEEPALIVE_MS - 1u, b),
		      0);
	zassert_equal(radiant_light_ctrl_next(&ctl, t + RADIANT_LIGHT_CTRL_KEEPALIVE_MS, b), 1);
	zassert_equal(b[0], RADIANT_PROFILE_LIGHT_PAGE_MAIN_ID);
	zassert_equal(radiant_profile_light_decode_main_id(b, &dev, &tt), 0);
	zassert_equal(dev, DEV);
	zassert_equal(tt, TT);
	t += RADIANT_LIGHT_CTRL_KEEPALIVE_MS;
	radiant_light_ctrl_tx_result(&ctl, false, t);
	zassert_equal(radiant_light_ctrl_next(&ctl, t + 1u, b), 0, "no retry storm");
	zassert_equal(radiant_light_ctrl_next(&ctl, t + RADIANT_LIGHT_CTRL_CONFIRM_MS, b), 1);
	radiant_light_ctrl_tx_result(&ctl, true, t + RADIANT_LIGHT_CTRL_CONFIRM_MS);
	zassert_equal(n_done, 1u, "a keep-alive is not a command");
	zassert_true(RADIANT_LIGHT_CTRL_KEEPALIVE_MS < 30000u);
}

/* The light keeps its network across a whole keep-alive driven session:
 * 5 minutes idle, the light's 2-minute timeout never fires. */
ZTEST(radiant_light_ctrl, test_keepalive_holds_the_light)
{
	uint32_t now = 0u;

	init_light();
	init_ctl(now);
	period(&now, true);
	zassert_equal(radiant_light_ctrl_connect(&ctl, 0u), 0);
	zassert_true(run_until_done(&now, 16) > 0);
	for (int i = 0; i < 5 * 60 * 8; i++) {
		period(&now, true);
	}
	zassert_equal(light.role, RADIANT_LIGHT_MAIN);
	zassert_true(ctl.connected);
}

/* The light leaves on its own (page 1 index 0): unconnected, no more
 * keep-alives. */
ZTEST(radiant_light_ctrl, test_light_leaves_on_its_own)
{
	uint8_t b[8];
	uint32_t now = 0u;

	init_light();
	init_ctl(now);
	period(&now, true);
	zassert_equal(radiant_light_ctrl_connect(&ctl, 0u), 0);
	zassert_true(run_until_done(&now, 16) > 0);
	/* No controller for over 2 minutes (5.2.5). */
	for (uint32_t i = 0u; i <= RADIANT_LIGHT_CONTROLLER_TIMEOUT_MSGS + 4u; i++) {
		radiant_light_master_next(&light, b);
		radiant_light_ctrl_rx(&ctl, b, now);
	}
	zassert_equal(light.role, RADIANT_LIGHT_UNCONNECTED);
	zassert_false(ctl.connected);
	zassert_equal(radiant_light_ctrl_next(&ctl, now + 60000u, b), 0);
}

/* Sequence numbers: never 255, never the one page 1 shows now. */
ZTEST(radiant_light_ctrl, test_sequence_numbers)
{
	struct radiant_profile_light_settings s = mode_cmd(6u);
	uint8_t page1[8];
	struct radiant_profile_light_state st;

	init_ctl(0u);
	memset(&st, 0, sizeof(st));
	st.light_type = RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT;
	st.battery = RADIANT_PROFILE_LIGHT_BATTERY_GOOD;
	st.seq = 0u;
	st.intensity = 0xFFu;
	st.beam_focus = 0xFFu;
	zassert_equal(radiant_profile_light_encode_state(&st, page1), 0);
	radiant_light_ctrl_rx(&ctl, page1, 0u);
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	zassert_equal(ctl.seq, 1u, "0 is what the light shows");
	radiant_light_ctrl_lost(&ctl);
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), -EAGAIN,
		      "lost: no page 1 to step past until it is heard again");

	st.seq = 1u;
	zassert_equal(radiant_profile_light_encode_state(&st, page1), 0);
	radiant_light_ctrl_rx(&ctl, page1, 0u);
	ctl.next_seq = 254u;
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	zassert_equal(ctl.seq, 254u);
	radiant_light_ctrl_lost(&ctl);
	st.seq = 254u;
	zassert_equal(radiant_profile_light_encode_state(&st, page1), 0);
	radiant_light_ctrl_rx(&ctl, page1, 0u);
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	zassert_equal(ctl.seq, 0u, "255 is invalid");
}

static void page1(uint8_t index, uint8_t seq, uint8_t *b);

/* Before the light's page 1 a command could take the number an old echo
 * still shows and be confirmed without arriving: refused (-EAGAIN), as a
 * Connect is, and nothing is used up. */
ZTEST(radiant_light_ctrl, test_command_waits_for_page1)
{
	struct radiant_profile_light_settings s = mode_cmd(6u);
	uint8_t b[8];

	init_ctl(0u);
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), -EAGAIN);
	zassert_equal(radiant_light_ctrl_group_sync(&ctl, false), -EAGAIN);
	zassert_false(radiant_light_ctrl_busy(&ctl));
	zassert_equal(radiant_light_ctrl_next(&ctl, 0u, b), 0, "nothing sent");
	page1(0u, 0u, b);
	radiant_light_ctrl_rx(&ctl, b, 0u);
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	zassert_equal(ctl.seq, 1u, "steps past the 0 the light shows");
}

static void page1(uint8_t index, uint8_t seq, uint8_t *b)
{
	struct radiant_profile_light_state st;

	memset(&st, 0, sizeof(st));
	st.light_index = index;
	st.light_type = RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT;
	st.battery = RADIANT_PROFILE_LIGHT_BATTERY_GOOD;
	st.seq = seq;
	st.intensity = 0xFFu;
	st.beam_focus = 0xFFu;
	zassert_equal(radiant_profile_light_encode_state(&st, b), 0);
}

/* On a main light's channel (index 1 heard), a relayed secondary's page 1
 * (index 2) is not this light's. On a light that never showed index 1, it
 * is: a secondary of another controller's network, which a Connect as
 * secondary needs page 1 of (7.17.6). */
ZTEST(radiant_light_ctrl, test_relayed_page1_is_ignored)
{
	struct radiant_profile_light_settings s = mode_cmd(6u);
	uint8_t b[8];

	init_ctl(0u);
	page1(1u, 9u, b);
	radiant_light_ctrl_rx(&ctl, b, 0u);
	zassert_true(ctl.seen_main);
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	zassert_equal(radiant_light_ctrl_next(&ctl, 0u, b), 1);
	page1(2u, ctl.seq, b);
	radiant_light_ctrl_rx(&ctl, b, 1u);
	zassert_true(radiant_light_ctrl_busy(&ctl));
	zassert_equal(ctl.state.light_index, 1u);

	init_ctl(0u);
	page1(2u, 9u, b);
	radiant_light_ctrl_rx(&ctl, b, 0u);
	zassert_true(ctl.state_valid, "its own page 1 under index 2");
	zassert_equal(ctl.state.light_index, 2u);
	page1(0u, 9u, b);
	radiant_light_ctrl_rx(&ctl, b, 0u);
	page1(1u, 9u, b);
	radiant_light_ctrl_rx(&ctl, b, 0u);
	page1(2u, 9u, b);
	radiant_light_ctrl_rx(&ctl, b, 0u);
	zassert_equal(ctl.state.light_index, 1u, "a main now: index 2 is relayed");
}

/* The light is lost with a command in flight: LOST, and the late event of
 * its transfer is harmless. Arguments are checked. */
ZTEST(radiant_light_ctrl, test_lost_light_and_arguments)
{
	struct radiant_light_ctrl_cfg cfg = {.keepalive_ms = 30000u};
	struct radiant_profile_light_settings s = mode_cmd(6u);
	uint8_t b[8];

	init_ctl(0u);
	zassert_equal(radiant_light_ctrl_connect(&ctl, 4u), -EINVAL, "the argument first");
	zassert_equal(radiant_light_ctrl_init(&ctl, &cfg, 0u), -EINVAL, "over 29 s");
	zassert_equal(ctl.device_number, DEV, "a refused cfg changes nothing");
	cfg.keepalive_ms = 1000u;
	cfg.confirm_ms = 1000u;
	zassert_equal(radiant_light_ctrl_init(&ctl, &cfg, 0u), -EINVAL);
	cfg.keepalive_ms = 0u;
	cfg.confirm_ms = 0u;
	zassert_equal(radiant_light_ctrl_init(&ctl, &cfg, 0u), 0);
	zassert_equal(radiant_light_ctrl_connect(&ctl, 0u), -ENODEV);
	zassert_equal(radiant_light_ctrl_set_light(&ctl, 0u, TT), -EINVAL);
	s.light_index = 2u;
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), -EINVAL, "L3 is Phase 4b");

	init_ctl(0u);
	hear_light(0u);
	s.light_index = 1u;
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	zassert_equal(radiant_light_ctrl_next(&ctl, 0u, b), 1);
	radiant_light_ctrl_lost(&ctl);
	zassert_equal(last_result, RADIANT_LIGHT_CTRL_LOST);
	zassert_false(radiant_light_ctrl_busy(&ctl));
	radiant_light_ctrl_tx_result(&ctl, false, 5u);
	zassert_equal(radiant_light_ctrl_next(&ctl, 6u, b), 0);
	zassert_equal(n_done, 1u);
}

/* L3: a second light and its controller, on their own channel. */
#define DEV2 59429u
#define TT2  0xF5u

static struct radiant_light_ctrl ctl2;
static struct radiant_light_master light2;
static unsigned int ctl2_sends;

static void init_net(uint32_t now)
{
	struct radiant_light_ctrl_cfg cfg = {
		.controller_id = CID,
		.done = on_done,
	};

	init_light();

	init_ctl(now);
	{
		struct radiant_light_master_cfg c = light.cfg;

		c.device_number = DEV2;
		c.trans_type = TT2;
		zassert_equal(radiant_light_master_init(&light2, &c), 0);
	}
	zassert_equal(radiant_light_ctrl_init(&ctl2, &cfg, now), 0);
	zassert_equal(radiant_light_ctrl_set_light(&ctl2, DEV2, TT2), 0);
	ctl2_sends = 0u;
}

static void send_one(struct radiant_light_ctrl *c, struct radiant_light_master *l,
		     uint32_t now, unsigned int *count)
{
	uint8_t body[8];

	if (radiant_light_ctrl_next(c, now, body) == 1) {
		if (count != NULL) {
			(*count)++;
		}
		(void)radiant_light_master_rx(l, body);
		radiant_light_ctrl_tx_result(c, true, now);
	}
}

/* One message of every channel: both controllers may send on their light's
 * broadcast channel, the main light runs a shared-channel message (the
 * secondary hears what is addressed to it or to every light, and answers
 * in a window addressed to it), both lights broadcast, both tick. */
static void net_period(uint32_t *now)
{
	struct radiant_light_action_args a;
	uint8_t body[8];
	uint8_t reply[8];
	bool acked;

	send_one(&ctl, &light, *now, NULL);
	send_one(&ctl2, &light2, *now, &ctl2_sends);
	(void)radiant_light_master_action(&light, &a);
	(void)radiant_light_master_action(&light2, &a);
	/* The main may still owe disconnects after it left: no role test. */
	if (light2.role == RADIANT_LIGHT_SECONDARY &&
	    radiant_light_master_next_shared(&light, body, &acked) == 0) {
		if (body[0] == 0u || body[0] == light2.index) {
			(void)radiant_light_master_rx_shared(&light2, body);
		}
		if (body[0] == light2.index &&
		    radiant_light_master_next_shared(&light2, reply, &acked) == 0) {
			(void)radiant_light_master_rx_shared(&light, reply);
		}
	}
	(void)radiant_light_master_action(&light, &a);
	(void)radiant_light_master_action(&light2, &a);
	radiant_light_master_next(&light, body);
	radiant_light_ctrl_rx(&ctl, body, *now);
	radiant_light_master_next(&light2, body);
	radiant_light_ctrl_rx(&ctl2, body, *now);
	radiant_light_master_tick(&light);
	radiant_light_master_tick(&light2);
	*now += MSG_MS;
}

static int net_until_done(uint32_t *now, int max)
{
	unsigned int before = n_done;

	for (int i = 0; i < max; i++) {
		net_period(now);
		if (n_done != before) {
			return i + 1;
		}
	}
	return -1;
}

static void form_net(uint32_t *now)
{
	int n;

	net_period(now);
	zassert_equal(radiant_light_ctrl_connect_main(&ctl,
		      RADIANT_PROFILE_LIGHT_CONNECT_STATE_STEADY, 1u), 0);
	zassert_equal(ctl.body[1], 1u);
	zassert_equal(ctl.body[2], 1u, "one secondary");
	n = net_until_done(now, 16);
	zassert_true(n > 0 && last_result == RADIANT_LIGHT_CTRL_OK, "main: %d", n);
	zassert_equal(ctl.role, RADIANT_LIGHT_CTRL_ROLE_MAIN);
	zassert_equal(light.role, RADIANT_LIGHT_MAIN);

	zassert_equal(radiant_light_ctrl_connect_secondary(&ctl2,
		      RADIANT_PROFILE_LIGHT_CONNECT_STATE_STEADY, 2u, DEV, TT), 0);
	/* The Edge's frame: 21 02 FF 04 58 8A 64 76. */
	zassert_equal(ctl2.body[1], 2u);
	zassert_equal(ctl2.body[2], 0xFFu);
	zassert_equal(ctl2.body[3], CID);
	zassert_equal(ctl2.body[4], 0x58u, "steady, taillight");
	zassert_equal(ctl2.body[5] | (ctl2.body[6] << 8), DEV);
	zassert_equal(ctl2.body[7], 0x76u, "the shared trans type");
	n = net_until_done(now, 16);
	zassert_true(n > 0 && last_result == RADIANT_LIGHT_CTRL_OK, "secondary: %d", n);
	zassert_equal(last_cmd, RADIANT_LIGHT_CTRL_CONNECT);
	zassert_equal(ctl2.role, RADIANT_LIGHT_CTRL_ROLE_SECONDARY);
	zassert_equal(ctl2.own_index, 2u);
	zassert_equal(light2.role, RADIANT_LIGHT_SECONDARY);
	zassert_equal(light2.index, 2u);
	zassert_equal(light2.main_device, DEV);
}

/* L3 as the Edge forms it: Connect index 1 with one secondary to the main
 * light, Connect index 2 with the main's channel ID to the other light, then
 * settings for light 2 through the main, confirmed by the page 1 it relays.
 * The secondary's own settings go to its own channel; another light's index
 * is refused there. */
ZTEST(radiant_light_ctrl, test_network_formed_like_the_edge)
{
	struct radiant_profile_light_settings s;
	uint8_t main_mode;
	uint32_t now = 1000u;
	int n;

	init_net(now);
	form_net(&now);
	zassert_equal(radiant_light_ctrl_connect_main(&ctl2, 0u, 1u), -EINVAL,
		      "a secondary's controller cannot make it a main");
	zassert_equal(radiant_light_ctrl_connect_secondary(&ctl, 0u, 2u, DEV2, TT2), -EINVAL,
		      "a main's controller cannot make it a secondary");

	main_mode = light.mode;
	s = mode_cmd(6u);
	s.light_index = 2u;
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	zassert_equal(ctl.target, 2u);
	n = net_until_done(&now, 48);
	zassert_true(n > 0 && last_result == RADIANT_LIGHT_CTRL_OK, "relayed: %d", n);
	zassert_equal(light2.mode, 6u);
	zassert_equal(light.mode, main_mode, "the main light kept its mode");
	zassert_equal(ctl.state.light_index, 1u, "the relayed page 1 is not the main's");

	s.light_index = 3u;
	zassert_equal(radiant_light_ctrl_settings(&ctl2, &s), -EINVAL);
	s.light_index = 2u;
	s.mode = 7u;
	zassert_equal(radiant_light_ctrl_settings(&ctl2, &s), 0);
	zassert_equal(ctl2.target, 0u, "its own page 1 confirms it");
	n = net_until_done(&now, 16);
	zassert_true(n > 0 && last_result == RADIANT_LIGHT_CTRL_OK, "own: %d", n);
	zassert_equal(light2.mode, 7u);
}

/* 5.2.4: only the main light's controller keeps the network alive. */
ZTEST(radiant_light_ctrl, test_keepalive_from_the_main_only)
{
	uint8_t body[8];
	uint32_t now = 1000u;
	unsigned int sends;

	init_net(now);
	form_net(&now);
	sends = ctl2_sends;
	for (int i = 0; i < 200; i++) { /* 25 s */
		net_period(&now);
	}
	zassert_equal(ctl2_sends, sends, "the secondary's controller sent again");
	zassert_true(ctl2.connected);
	zassert_equal(light2.role, RADIANT_LIGHT_SECONDARY);
	now += RADIANT_LIGHT_CTRL_KEEPALIVE_MS;
	zassert_equal(radiant_light_ctrl_next(&ctl2, now, body), 0);
	zassert_equal(radiant_light_ctrl_next(&ctl, now, body), 1);
	zassert_equal(body[0], RADIANT_PROFILE_LIGHT_PAGE_MAIN_ID);
}

/* 5.2.6.1: a Connect to the main light with a higher count grows the
 * network; the main light's controller may do it, and the secondary's
 * controller hears its light's own page 1 under index 2. */
ZTEST(radiant_light_ctrl, test_grow_and_own_index)
{
	uint32_t now = 1000u;
	int n;

	init_net(now);
	form_net(&now);
	zassert_equal(radiant_light_ctrl_connect_main(&ctl, 0u, 2u), 0);
	zassert_equal(ctl.body[2], 2u);
	n = net_until_done(&now, 16);
	zassert_true(n > 0 && last_result == RADIANT_LIGHT_CTRL_OK, "grow: %d", n);
	zassert_equal(light.n_secondaries, 2u);
	zassert_equal(ctl2.state.light_index, 2u, "its own page 1, index 2");
	zassert_equal(radiant_light_ctrl_connect_main(&ctl, 0u, 63u), -EINVAL);

	/* A Disconnect for every light: both controllers are unconnected
	 * once their light's own page 1 shows index 0. */
	zassert_equal(radiant_light_ctrl_disconnect(&ctl), 0);
	n = net_until_done(&now, 16);
	zassert_true(n > 0 && last_result == RADIANT_LIGHT_CTRL_OK, "disconnect: %d", n);
	zassert_equal(ctl.role, 0u);
	for (int i = 0; i < 48 && ctl2.connected; i++) {
		net_period(&now);
	}
	zassert_false(ctl2.connected, "the secondary never left");
	zassert_equal(ctl2.role, 0u);
	zassert_equal(ctl2.own_index, 0u);
}

/* The planner (5.2.2, 5.2.3.1). */
ZTEST(radiant_light_ctrl, test_net_plan)
{
	struct radiant_light_seen l[3];
	struct radiant_light_plan p;
	const uint32_t now = 100000u;

	memset(l, 0, sizeof(l));
	for (int i = 0; i < 3; i++) {
		l[i].device_number = (uint16_t)(100 + i);
		l[i].rssi = (int8_t)(-70 + 5 * i);
		l[i].changed_ms = 0u;
	}
	zassert_equal(radiant_light_net_plan(l, 0u, now, &p), 0);
	zassert_equal(p.kind, RADIANT_LIGHT_PLAN_NONE);
	zassert_equal(radiant_light_net_plan(NULL, 1u, now, &p), -EINVAL);
	zassert_equal(radiant_light_net_plan(l, RADIANT_LIGHT_NET_MAX + 1u, now, &p), -EINVAL);

	/* All unconnected: the strongest is the main, the rest in order. */
	zassert_equal(radiant_light_net_plan(l, 3u, now, &p), 0);
	zassert_equal(p.kind, RADIANT_LIGHT_PLAN_FORM);
	zassert_equal(p.main, 2u);
	zassert_equal(p.n_secondaries, 2u);
	zassert_equal(p.secondary[0], 0u);
	zassert_equal(p.secondary[1], 1u);
	/* Unknown RSSI: the first seen. */
	for (int i = 0; i < 3; i++) {
		l[i].rssi = RADIANT_LIGHT_RSSI_NONE;
	}
	zassert_equal(radiant_light_net_plan(l, 3u, now, &p), 0);
	zassert_equal(p.main, 0u);
	/* A main that cannot poll the others is passed over... */
	l[0].max_secondaries = 1u;
	zassert_equal(radiant_light_net_plan(l, 3u, now, &p), 0);
	zassert_equal(p.main, 1u);
	/* ...unless none can: the strongest, and what it cannot poll is left out. */
	l[1].max_secondaries = 1u;
	l[2].max_secondaries = 1u;
	zassert_equal(radiant_light_net_plan(l, 3u, now, &p), 0);
	zassert_equal(p.main, 0u);
	zassert_equal(p.n_secondaries, 1u);
	zassert_equal(p.secondary[0], 1u);

	/* Mixed and changing: wait, across a clock wrap too. */
	l[1].light_index = 2u;
	l[1].changed_ms = now - 4999u;
	zassert_equal(radiant_light_net_plan(l, 3u, now, &p), 0);
	zassert_equal(p.kind, RADIANT_LIGHT_PLAN_WAIT);
	l[1].changed_ms = 0xFFFFFFFFu - 100u;
	zassert_equal(radiant_light_net_plan(l, 3u, 4000u, &p), 0);
	zassert_equal(p.kind, RADIANT_LIGHT_PLAN_WAIT);
	/* Settled with no main light in sight: ask the connected one. */
	l[1].changed_ms = now - 5000u;
	zassert_equal(radiant_light_net_plan(l, 3u, now, &p), 0);
	zassert_equal(p.kind, RADIANT_LIGHT_PLAN_ASK_MAIN);
	zassert_equal(p.main, 1u);
	/* The main light in sight: join it. */
	l[2].light_index = 1u;
	zassert_equal(radiant_light_net_plan(l, 3u, now, &p), 0);
	zassert_equal(p.kind, RADIANT_LIGHT_PLAN_JOIN);
	zassert_equal(p.main, 2u);
	/* All connected never waits: nothing is changing state. */
	l[0].light_index = 3u;
	l[0].changed_ms = now;
	zassert_equal(radiant_light_net_plan(l, 3u, now, &p), 0);
	zassert_equal(p.kind, RADIANT_LIGHT_PLAN_JOIN);
}

/* Review fixes: a network only grows and only as far as page 2 says
 * (the light refuses either without changing page 1, which already shows
 * our ID); a secondary cannot address index 1; a refused Settings does not
 * use up a sequence number. */
ZTEST(radiant_light_ctrl, test_counts_and_refusals)
{
	struct radiant_profile_light_settings s;
	uint32_t now = 1000u;
	uint8_t seq;

	init_net(now);
	net_period(&now);
	zassert_equal(radiant_light_ctrl_connect_main(&ctl, 0u, 9u), 0,
		      "page 2 not heard yet: the light decides");
	zassert_true(net_until_done(&now, 80) > 0, "4 tries, 2 s apart");
	zassert_equal(last_result, RADIANT_LIGHT_CTRL_FAILED, "it refused (8 max)");
	for (int i = 0; i < 8 && ctl.max_secondaries == 0u; i++) {
		net_period(&now);
	}
	zassert_equal(ctl.max_secondaries, RADIANT_LIGHT_MAX_SECONDARIES);
	zassert_equal(radiant_light_ctrl_connect_main(&ctl, 0u, 9u), -EINVAL);
	form_net(&now);
	zassert_equal(ctl.n_secondaries, 1u);
	zassert_equal(radiant_light_ctrl_connect_main(&ctl, 0u, 0u), -EINVAL,
		      "0xFF would ask for fewer");
	zassert_equal(radiant_light_ctrl_connect(&ctl, 0u), -EINVAL);
	zassert_equal(radiant_light_ctrl_connect_main(&ctl, 0u, 1u), 0, "the same count");
	zassert_true(net_until_done(&now, 16) > 0 && last_result == RADIANT_LIGHT_CTRL_OK);

	s = mode_cmd(6u);
	s.light_index = 1u;
	zassert_equal(radiant_light_ctrl_settings(&ctl2, &s), -EINVAL);
	seq = ctl2.next_seq;
	s.light_index = 2u;
	s.mode = 16u; /* not a mode that encodes */
	zassert_equal(radiant_light_ctrl_settings(&ctl2, &s), -EINVAL);
	zassert_equal(ctl2.next_seq, seq, "a refused command used no number");
}

ZTEST_SUITE(radiant_light_ctrl, NULL, NULL, NULL, NULL, NULL);
