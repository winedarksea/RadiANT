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

static void init_light(void)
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
	zassert_equal(radiant_light_master_init(&light, &c), 0);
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
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	zassert_true(run_until_done(&now, 16) > 0);
	zassert_equal(last_result, RADIANT_LIGHT_CTRL_OK);
	zassert_equal(light.mode, 7u);
	zassert_false(ctl.connected, "no keep-alive owed");
}

/* 5.4.1: a failed transfer goes again at once with the same bytes (the
 * same sequence number). */
ZTEST(radiant_light_ctrl, test_failed_transfer_is_resent_unchanged)
{
	struct radiant_profile_light_settings s = mode_cmd(6u);
	uint8_t a[8];
	uint8_t b[8];

	init_ctl(0u);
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

	ctl.next_seq = 254u;
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	zassert_equal(ctl.seq, 254u);
	radiant_light_ctrl_lost(&ctl);
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	zassert_equal(ctl.seq, 0u, "255 is invalid");
}

/* A relayed secondary's page 1 (index 2) is not this light's. */
ZTEST(radiant_light_ctrl, test_relayed_page1_is_ignored)
{
	struct radiant_profile_light_settings s = mode_cmd(6u);
	struct radiant_profile_light_state st;
	uint8_t b[8];

	init_ctl(0u);
	zassert_equal(radiant_light_ctrl_settings(&ctl, &s), 0);
	zassert_equal(radiant_light_ctrl_next(&ctl, 0u, b), 1);
	memset(&st, 0, sizeof(st));
	st.light_index = 2u;
	st.light_type = RADIANT_PROFILE_LIGHT_TYPE_TAILLIGHT;
	st.battery = RADIANT_PROFILE_LIGHT_BATTERY_GOOD;
	st.seq = ctl.seq;
	st.intensity = 0xFFu;
	st.beam_focus = 0xFFu;
	zassert_equal(radiant_profile_light_encode_state(&st, b), 0);
	radiant_light_ctrl_rx(&ctl, b, 1u);
	zassert_true(radiant_light_ctrl_busy(&ctl));
	zassert_false(ctl.state_valid);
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

ZTEST_SUITE(radiant_light_ctrl, NULL, NULL, NULL, NULL, NULL);
