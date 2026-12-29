/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The multi-address sweep (CONFIG_RADIANT_SEARCH_MULTI_ADDR, ADR 0029).
 *
 * Built only in the radiant.unit.multi_addr scenario. With the option off the
 * same scenarios are the ordinary single-address suites (test_search.c,
 * test_search_rf.c), which run unchanged in every other scenario.
 *
 * What is pinned here: the sweep rotates only over addresses that have a live
 * search; a frame heard on one address never reaches a channel on another;
 * each address keeps its own place in its pass, across rotation and across its
 * searches stopping and starting; and with one address the sweep is the
 * single-address sweep, set for set.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/toolchain.h>
#include <zephyr/ztest.h>

#include "../fake_radio.h"

#include <radiant/radiant_frame.h>
#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_search.h>

#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)

static struct radiant_search g_s;
static struct radiant_search_window g_w;
static uint32_t g_op;

#define N_CAP 32u
static uint8_t g_acq_chan[N_CAP];
static uint16_t g_acq_dev[N_CAP];
static uint32_t g_n_acq;

static void on_acquired(uint8_t channel, const struct radiant_search_result *r, void *user)
{
	ARG_UNUSED(user);
	if (g_n_acq < N_CAP) {
		g_acq_chan[g_n_acq] = channel;
		g_acq_dev[g_n_acq] = r->id.device_number;
	}
	g_n_acq++;
}

static const struct radiant_search_cbs cbs = { .acquired = on_acquired };

static void rx_cb(const struct radiant_rx_event *evt, void *user)
{
	ARG_UNUSED(user);
	radiant_search_on_rx(&g_s, evt);
}

static const struct radiant_radio_cbs radio_cbs = { .rx = rx_cb, .tx = NULL };

static const uint8_t payload8[8] = { 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17 };

/* Two private addresses (native addresses of two keys; any valid pair would
 * do here). */
static const uint8_t addr_x[2] = { 0x72u, 0x18u };
static const uint8_t addr_y[2] = { 0xC5u, 0x95u };

static void setup(void *f)
{
	ARG_UNUSED(f);
	fake_radio_reset();
	fake_radio_caps_preset_nrf_long_match();
	memset(&g_s, 0, sizeof(g_s));
	g_n_acq = 0u;
}

ZTEST_SUITE(radiant_search_multi, NULL, NULL, setup, NULL, NULL);

static void up(void)
{
	struct radiant_search_cfg cfg;

	radiant_search_cfg_default(&cfg); /* primary = A6 C5 */
	zassert_ok(radiant_search_init(&g_s, &cfg, &cbs, NULL));
	zassert_ok(radiant_radio_init(&radio_cbs, NULL));
	zassert_ok(radiant_radio_enable());
}

static void begin_on(uint8_t ch, enum radiant_search_mode mode, const uint8_t *addr)
{
	struct radiant_search_id_filter want;

	memset(&want, 0, sizeof(want));
	if (addr != NULL) {
		want.has_addr = true;
		memcpy(want.net_addr, addr, 2u);
	}
	zassert_ok(radiant_search_begin(&g_s, ch, mode, &want, radiant_radio_now(),
					RADIANT_SEARCH_TIMEOUT_NONE));
}

static int win_open(void)
{
	struct radiant_rx_req req;
	radiant_time_t earliest =
		radiant_radio_now() + radiant_radio_caps_get()->min_arm_lead_us + 100u;
	int rc = radiant_search_window(&g_s, earliest, &g_w);

	if (rc != RADIANT_SEARCH_OK) {
		return rc;
	}
	memset(&req, 0, sizeof(req));
	req.fmt = g_w.fmt;
	req.rf_index = g_w.rf_index;
	req.filters = g_w.filters;
	req.n_filters = g_w.n_filters;
	req.t_open = g_w.t_open;
	req.t_close = g_w.t_close;
	req.flags = g_w.flags;
	zassert_ok(radiant_radio_rx(&req, &g_op));
	radiant_search_armed(&g_s, g_op, req.t_open, req.t_close);
	return RADIANT_SEARCH_OK;
}

static void win_run(void)
{
	fake_radio_advance_past_close(g_w.t_close);
	radiant_search_tick(&g_s, radiant_radio_now());
}

static bool win_on(const uint8_t *addr)
{
	return g_w.filters[0].addr[0] == addr[0] && g_w.filters[0].addr[1] == addr[1];
}

/* A device whose low byte sits in the window's first filter, aired on addr. */
static void air_on(const uint8_t *addr, uint16_t devhi, uint16_t *dev_out)
{
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint16_t dev = (uint16_t)((devhi << 8) | g_w.filters[0].addr[2]);
	uint8_t len = fake_radio_build_ant_frame(frame, dev, 0x0Bu, 5u, payload8);

	frame[0] = addr[0];
	frame[1] = addr[1];
	zassert_ok(fake_radio_air_frame(g_w.t_open + 1000u, frame, len));
	if (dev_out != NULL) {
		*dev_out = dev;
	}
}

/* One address wanted: the sweep never leaves it and walks its sets in order,
 * exactly the single-address sweep. */
ZTEST(radiant_search_multi, test_one_address_is_the_single_address_sweep)
{
	up();
	begin_on(0u, RADIANT_SEARCH_MODE_SCAN, NULL);
	for (uint16_t k = 0u; k < 40u; k++) {
		zassert_equal(RADIANT_SEARCH_OK, win_open());
		zassert_true(win_on(radiant_net_addr_ant_plus), "window %u", k);
		zassert_equal(k % 32u, g_w.set_index, "window %u", k);
		win_run();
	}
	zassert_equal(0u, radiant_search_get_stats(&g_s)->lane_switches);

	/* A keyed channel on the primary address is the same lane. */
	begin_on(1u, RADIANT_SEARCH_MODE_SCAN, radiant_net_addr_ant_plus);
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_true(win_on(radiant_net_addr_ant_plus));
	win_run();
	zassert_equal(0u, radiant_search_get_stats(&g_s)->lane_switches);
}

/* Only a private search: the sweep goes to its address and stays. */
ZTEST(radiant_search_multi, test_a_lone_private_search_moves_the_sweep_to_its_address)
{
	up();
	begin_on(0u, RADIANT_SEARCH_MODE_SCAN, addr_x);
	for (uint16_t k = 0u; k < 5u; k++) {
		zassert_equal(RADIANT_SEARCH_OK, win_open());
		zassert_true(win_on(addr_x), "window %u", k);
		zassert_equal(k, g_w.set_index);
		win_run();
	}
	zassert_equal(1u, radiant_search_get_stats(&g_s)->lane_switches);
}

/* Rotation covers exactly the addresses with live searches, one set each. */
ZTEST(radiant_search_multi, test_rotation_covers_only_addresses_with_live_searches)
{
	uint32_t sw;

	up();
	begin_on(0u, RADIANT_SEARCH_MODE_SCAN, NULL);
	begin_on(1u, RADIANT_SEARCH_MODE_SCAN, addr_x);
	for (uint16_t k = 0u; k < 8u; k++) {
		zassert_equal(RADIANT_SEARCH_OK, win_open());
		zassert_true(win_on((k % 2u) == 0u ? radiant_net_addr_ant_plus : addr_x),
			     "window %u on %02x %02x", k, g_w.filters[0].addr[0],
			     g_w.filters[0].addr[1]);
		win_run();
	}

	/* The private search ends: back to the primary alone. */
	zassert_ok(radiant_search_end(&g_s, 1u));
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	win_run();
	sw = radiant_search_get_stats(&g_s)->lane_switches;
	for (uint16_t k = 0u; k < 6u; k++) {
		zassert_equal(RADIANT_SEARCH_OK, win_open());
		zassert_true(win_on(radiant_net_addr_ant_plus), "window %u", k);
		win_run();
	}
	zassert_equal(sw, radiant_search_get_stats(&g_s)->lane_switches);
}

/* With MULTI_ADDR_MAX (2) addresses wanted, a third waits: the cap holds. */
ZTEST(radiant_search_multi, test_addresses_past_the_cap_are_not_swept)
{
	up();
	begin_on(0u, RADIANT_SEARCH_MODE_SCAN, NULL);
	begin_on(1u, RADIANT_SEARCH_MODE_SCAN, addr_x);
	begin_on(2u, RADIANT_SEARCH_MODE_SCAN, addr_y);
	for (uint16_t k = 0u; k < 8u; k++) {
		zassert_equal(RADIANT_SEARCH_OK, win_open());
		if (CONFIG_RADIANT_SEARCH_MULTI_ADDR_MAX == 2) {
			zassert_false(win_on(addr_y), "window %u swept a third address", k);
		}
		win_run();
	}
}

/* A frame on address X never reaches a channel on another address, and a
 * frame on the primary never reaches the channel on X. */
ZTEST(radiant_search_multi, test_a_frame_on_one_address_never_satisfies_a_channel_on_another)
{
	uint16_t dev = 0u;

	up();
	begin_on(0u, RADIANT_SEARCH_MODE_SCAN, NULL);
	begin_on(1u, RADIANT_SEARCH_MODE_SCAN, addr_x);

	/* Window 0: primary. */
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_true(win_on(radiant_net_addr_ant_plus));
	air_on(radiant_net_addr_ant_plus, 0x05u, &dev);
	win_run();
	zassert_equal(1u, g_n_acq);
	zassert_equal(0u, g_acq_chan[0], "the primary frame reached ch%u", g_acq_chan[0]);
	zassert_equal(dev, g_acq_dev[0]);

	/* Window 1: X. */
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_true(win_on(addr_x));
	air_on(addr_x, 0x06u, &dev);
	win_run();
	zassert_equal(2u, g_n_acq);
	zassert_equal(1u, g_acq_chan[1], "the X frame reached ch%u", g_acq_chan[1]);
	zassert_equal(dev, g_acq_dev[1]);
}

/* Both channels ACQUIRE wildcard: each takes only a device on its own address,
 * so the one-claim-per-frame tie-break is per address. */
ZTEST(radiant_search_multi, test_acquire_claims_stay_on_their_address)
{
	up();
	begin_on(0u, RADIANT_SEARCH_MODE_ACQUIRE, addr_x);
	begin_on(1u, RADIANT_SEARCH_MODE_ACQUIRE, NULL);

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_true(win_on(radiant_net_addr_ant_plus));
	air_on(radiant_net_addr_ant_plus, 0x05u, NULL);
	win_run();
	zassert_equal(1u, g_n_acq);
	zassert_equal(1u, g_acq_chan[0], "ch0 on X took a primary device");
	zassert_true(radiant_search_is_searching(&g_s, 0u));
}

/* Each address resumes its pass where it left off: interleaved, and after its
 * searches stop and start again. */
ZTEST(radiant_search_multi, test_each_address_resumes_its_own_pass)
{
	uint16_t next_x = 0u;
	uint16_t next_p = 0u;

	up();
	begin_on(0u, RADIANT_SEARCH_MODE_SCAN, NULL);
	begin_on(1u, RADIANT_SEARCH_MODE_SCAN, addr_x);
	for (uint16_t k = 0u; k < 10u; k++) {
		zassert_equal(RADIANT_SEARCH_OK, win_open());
		if (win_on(addr_x)) {
			zassert_equal(next_x, g_w.set_index, "X window %u", k);
			next_x++;
		} else {
			zassert_equal(next_p, g_w.set_index, "primary window %u", k);
			next_p++;
		}
		win_run();
	}
	zassert_equal(5u, next_x);

	/* X goes quiet for a while: the primary runs alone. */
	zassert_ok(radiant_search_end(&g_s, 1u));
	for (uint16_t k = 0u; k < 6u; k++) {
		zassert_equal(RADIANT_SEARCH_OK, win_open());
		zassert_true(win_on(radiant_net_addr_ant_plus));
		zassert_equal(next_p, g_w.set_index);
		next_p++;
		win_run();
	}

	/* X comes back and picks up at its sixth set, not its first. */
	begin_on(1u, RADIANT_SEARCH_MODE_SCAN, addr_x);
	for (uint16_t k = 0u; k < 4u; k++) {
		zassert_equal(RADIANT_SEARCH_OK, win_open());
		if (win_on(addr_x)) {
			zassert_equal(next_x, g_w.set_index, "X resumed at set %u",
				      g_w.set_index);
			next_x++;
		}
		win_run();
	}
	zassert_true(next_x > 5u, "X never got a window");
}

/* A named device on X beside a wildcard on the primary: X's turns all go to
 * its set, and the primary still walks every set in order. */
ZTEST(radiant_search_multi, test_a_named_only_address_visits_only_its_set)
{
	struct radiant_search_id_filter want;
	uint16_t next_p = 0u;
	uint16_t on_x = 0u;
	uint16_t set;

	up();
	memset(&want, 0, sizeof(want));
	want.device_number = 0x05A1u;
	want.has_addr = true;
	memcpy(want.net_addr, addr_x, 2u);
	set = radiant_search_set_for_devnum(&g_s, want.device_number);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	begin_on(1u, RADIANT_SEARCH_MODE_SCAN, NULL);

	for (uint16_t k = 0u; k < 24u; k++) {
		zassert_equal(RADIANT_SEARCH_OK, win_open());
		if (win_on(addr_x)) {
			zassert_equal(set, g_w.set_index, "X on set %u", g_w.set_index);
			on_x++;
		} else {
			zassert_equal(next_p, g_w.set_index, "primary window %u", k);
			next_p++;
		}
		win_run();
	}
	zassert_equal(12u, on_x);
	zassert_equal(12u, next_p);
}

/* A device seen on X steers only a channel on X, never one on the primary. */
ZTEST(radiant_search_multi, test_the_seen_cache_is_per_address)
{
	struct radiant_channel_id id = { .device_number = 0x0533u,
					 .device_type = 0x0Bu,
					 .trans_type = 5u };
	struct radiant_search_id_filter want;
	uint16_t set = 0u;

	up();
	radiant_search_seen_note_addr(&g_s, &id, radiant_radio_now(),
				      RADIANT_RF_INDEX_ANT_PLUS, addr_x);
	set = radiant_search_set_for_devnum(&g_s, id.device_number);
	zassert_not_equal(0u, set, "setup: pick a device outside set 0");

	/* A wildcard ACQUIRE on the primary is not steered to it. */
	memset(&want, 0, sizeof(want));
	want.device_type = 0x0Bu;
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(0u, g_w.set_index, "steered by a device heard on X");
	win_run();
	zassert_ok(radiant_search_end(&g_s, 0u));

	/* The same search on X is. */
	want.has_addr = true;
	memcpy(want.net_addr, addr_x, 2u);
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE, &want,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_true(win_on(addr_x));
	zassert_equal(set, g_w.set_index, "not steered on its own address");
	win_run();
}

#endif /* CONFIG_RADIANT_SEARCH_MULTI_ADDR */
