/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original clean-room work. Written against radiant_search.h,
 * radiant_frame.h, radiant_radio_hal.h, fake_radio.h and the measurements in
 * docs/evidence/spike-a-results.md and docs/evidence/spike-b-results.md. Nothing here derives
 * from sdk-ant, libant.a, or any ANT+ device profile document.
 *
 * Tests for wildcard search. radiant_search.c is policy, not plumbing, so every
 * test is about a decision. The seven that earn their place:
 *
 *   1. THE SWEEP IS ARITHMETIC: 8 filters -> 32 sets, 2 filters -> 128 sets,
 *      same code and instance shape. Running at fake_radio_caps_preset_rail()
 *      is the only thing that catches a hardcoded 8 before a RAIL backend
 *      exists.
 *   2. NOISE WITH A BAD CRC NEVER ACQUIRES - the single most important test
 *      here. Noise fires the 3-byte matcher ~1.4/s with eight filters armed
 *      (docs/evidence/spike-b-results.md, TX off), so ranking on match count would
 *      acquire a device number out of thermal noise within seconds.
 *   3. devnum_lo COMES FROM THE FILTER INDEX, proved by delivering a frame
 *      whose own low byte disagrees with the filter it arrived on and
 *      requiring the filter to win.
 *   4. ONE SWEEP SERVES EVERY SEARCHING CHANNEL - without it eight searches
 *      take ~64 s and tools/ant_session.py fails outright.
 *   5. THE SEEN CACHE STEERS, AND EXPIRES, so it never steers at a sensor
 *      that left the room.
 *   6. A TRUNCATED WINDOW DOES NOT SKIP A SET - the scheduler cuts search
 *      short for tracked channels, and a short window advancing the sweep
 *      would silently degrade coverage from certain-within-one-sweep to
 *      probabilistic.
 *   7. IDLE AND ZERO VIOLATIONS AT THE END OF EVERY TEST, via end_of_test().
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/toolchain.h>
#include <zephyr/ztest.h>

#include "../fake_radio.h"
#include "../full_table.h"

#include <radiant/radiant_frame.h>
#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_search.h>
#include <radiant/radiant_sched.h>

/* ---------------------------------------------------------------------------
 * Fixtures
 * ---------------------------------------------------------------------------
 */

static struct radiant_search g_s;

/* What the acquired/timeout callbacks recorded. */
#define CAP_MAX 32
struct capture {
	uint32_t n_acquired;
	uint32_t n_timeout;
	uint8_t  chan[CAP_MAX];
	struct radiant_search_result res[CAP_MAX];
	uint8_t  timeout_chan[CAP_MAX];
	uint32_t n_timeout_chan;
	/* Windows completed at the moment of each acquisition, so a test can
	 * assert that two channels were served by the SAME window rather than
	 * by two. */
	uint32_t at_window[CAP_MAX];
};
static struct capture g_cap;
static uint32_t g_windows_run;

static void on_acquired(uint8_t channel, const struct radiant_search_result *r, void *user)
{
	ARG_UNUSED(user);
	if (g_cap.n_acquired < CAP_MAX) {
		g_cap.chan[g_cap.n_acquired] = channel;
		g_cap.res[g_cap.n_acquired] = *r;
		g_cap.at_window[g_cap.n_acquired] = g_windows_run;
	}
	g_cap.n_acquired++;
}

static void on_timeout(uint8_t channel, void *user)
{
	ARG_UNUSED(user);
	if (g_cap.n_timeout_chan < CAP_MAX) {
		g_cap.timeout_chan[g_cap.n_timeout_chan] = channel;
		g_cap.n_timeout_chan++;
	}
	g_cap.n_timeout++;
}

static const struct radiant_search_cbs search_cbs = {
	.acquired = on_acquired,
	.timeout = on_timeout,
};

/* A permit callback that turns down named (channel, device number) pairs and
 * permits everything else - the shape of a device ID exclusion list, which is
 * what the dongle wires it to. */
#define DENY_MAX 4
struct deny_rule {
	uint8_t  channel;
	uint16_t device_number;
};
struct permit_log {
	struct deny_rule rule[DENY_MAX];
	uint8_t  n_rules;
	uint32_t n_calls;
	uint32_t n_denied;
};
static struct permit_log g_permit;

static bool on_permit(uint8_t channel, const struct radiant_channel_id *id, void *user)
{
	ARG_UNUSED(user);
	g_permit.n_calls++;
	for (uint8_t i = 0; i < g_permit.n_rules; i++) {
		if (g_permit.rule[i].channel == channel &&
		    g_permit.rule[i].device_number == id->device_number) {
			g_permit.n_denied++;
			return false;
		}
	}
	return true;
}

static void deny(uint8_t channel, uint16_t device_number)
{
	zassert_true(g_permit.n_rules < DENY_MAX);
	g_permit.rule[g_permit.n_rules].channel = channel;
	g_permit.rule[g_permit.n_rules].device_number = device_number;
	g_permit.n_rules++;
}

static const struct radiant_search_cbs search_cbs_permit = {
	.acquired = on_acquired,
	.timeout = on_timeout,
	.permit = on_permit,
};

/* The HAL rx callback forwards straight into the module, exactly what
 * radiant_sched.c will do; nothing in this path calls the HAL, so a violation
 * here means a real contract breach, not a noisy fixture. */
static void rx_cb(const struct radiant_rx_event *evt, void *user)
{
	ARG_UNUSED(user);
	radiant_search_on_rx(&g_s, evt);
}

static const struct radiant_radio_cbs radio_cbs = {
	.rx = rx_cb,
	.tx = NULL,
};

static const uint8_t payload8[8] = { 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17 };

static const struct radiant_search_id_filter want_any = { 0u, 0u, 0u };

static void bring_up_with(bool report_crc_fail, const struct radiant_search_cbs *cbs)
{
	struct radiant_search_cfg cfg;

	memset(&g_s, 0, sizeof(g_s));
	memset(&g_cap, 0, sizeof(g_cap));
	memset(&g_permit, 0, sizeof(g_permit));
	g_windows_run = 0u;

	radiant_search_cfg_default(&cfg);
	cfg.report_crc_fail = report_crc_fail;

	zassert_ok(radiant_search_init(&g_s, &cfg, cbs, NULL));
	zassert_ok(radiant_radio_init(&radio_cbs, NULL));
	zassert_ok(radiant_radio_enable());
}

static void bring_up(bool report_crc_fail)
{
	bring_up_with(report_crc_fail, &search_cbs);
}

static void setup(void *f)
{
	ARG_UNUSED(f);
	fake_radio_reset();
	/* The 32-set sweep geometry these cases test: the nRF without the
	 * ADR 0022 wildcard. Cases that want it set it themselves. */
	fake_radio_caps_preset_nrf_long_match();
}

static void end_of_test(void)
{
	zassert_true(fake_radio_is_idle(), "%s", fake_radio_busy_reason());
	zassert_equal(0u, fake_radio_viol_count(), "%s",
		      fake_radio_viol_name(fake_radio_viol(0)->code));
}

extern void (*radiant_test_crit_probe)(bool entering);

/* The critical-section probe (test_begin_publishes_the_record_whole) must
 * never outlive its case, failed or not: other suites share the hook. */
static void teardown(void *f)
{
	ARG_UNUSED(f);
	radiant_test_crit_probe = NULL;
}

ZTEST_SUITE(radiant_search, NULL, NULL, setup, teardown, NULL);

/* ---------------------------------------------------------------------------
 * The pump - a two-line stand-in for radiant_sched.c
 *
 * The module never touches the radio, so the suite arms for it - the same
 * three calls the scheduler will make, which is how the API's shape gets
 * checked.
 * ---------------------------------------------------------------------------
 */

static struct radiant_search_window g_w;
static uint32_t g_op;

/* Ask for a window and arm it. Returns the radiant_search_window() code. */
static int win_open(void)
{
	struct radiant_rx_req req;
	radiant_time_t earliest;
	int rc;

	/* The scheduler, not the search module, owns the arming lead; getting
	 * this wrong shows up as RADIANT_RADIO_ETIME below. */
	earliest = radiant_radio_now() + radiant_radio_caps_get()->min_arm_lead_us + 100u;

	rc = radiant_search_window(&g_s, earliest, &g_w);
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

/* Same, but the scheduler gave back only len_us of it - a tracked channel
 * wanted the radio. */
static int win_open_truncated(uint32_t len_us)
{
	struct radiant_rx_req req;
	radiant_time_t earliest;
	int rc;

	earliest = radiant_radio_now() + radiant_radio_caps_get()->min_arm_lead_us + 100u;

	rc = radiant_search_window(&g_s, earliest, &g_w);
	if (rc != RADIANT_SEARCH_OK) {
		return rc;
	}

	memset(&req, 0, sizeof(req));
	req.fmt = g_w.fmt;
	req.rf_index = g_w.rf_index;
	req.filters = g_w.filters;
	req.n_filters = g_w.n_filters;
	req.t_open = g_w.t_open;
	req.t_close = g_w.t_open + len_us;
	req.flags = g_w.flags;

	zassert_ok(radiant_radio_rx(&req, &g_op));
	radiant_search_armed(&g_s, g_op, req.t_open, req.t_close);
	return RADIANT_SEARCH_OK;
}

/* Let the armed window run to its close and hand the module the time. */
static void win_run(void)
{
	const struct fake_radio_arm *a = fake_radio_arm_for_op(g_op);

	zassert_not_null(a);
	fake_radio_advance_past_close(a->t_close);
	g_windows_run++;
	radiant_search_tick(&g_s, radiant_radio_now());
}

/* Run windows until nothing is searching or the budget runs out. Returns how
 * many windows ran. */
static uint32_t pump(uint32_t max_windows)
{
	uint32_t n = 0;

	while (n < max_windows) {
		if (win_open() != RADIANT_SEARCH_OK) {
			break;
		}
		win_run();
		n++;
	}
	return n;
}

/* ---------------------------------------------------------------------------
 * 1. The sweep is arithmetic, at both capabilities
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_search, test_sweep_geometry_nrf)
{
	bring_up(false);

	zassert_equal(8u, radiant_search_filters_per_window(&g_s));
	zassert_equal(32u, radiant_search_sets(&g_s));
	/* 32 x 260 ms = 8.32 s worst case, comfortably inside ANT's 25 s
	 * default search timeout. */
	zassert_equal(32ULL * RADIANT_SEARCH_DWELL_DEFAULT_US, radiant_search_sweep_us(&g_s));

	end_of_test();
}

ZTEST(radiant_search, test_sweep_geometry_rail)
{
	fake_radio_caps_preset_rail();
	bring_up(false);

	zassert_equal(2u, radiant_search_filters_per_window(&g_s));
	zassert_equal(128u, radiant_search_sets(&g_s));
	/* 33.3 s, which is OUTSIDE ANT's 25 s default timeout. That is a real
	 * consequence of a two-filter radio and a fact a RAIL backend has to
	 * answer for; it is asserted here so the number is on the record rather
	 * than discovered when the second backend fails to pair. */
	zassert_true(radiant_search_sweep_us(&g_s) > 25000000ULL);

	end_of_test();
}

/* ---------------------------------------------------------------------------
 * 1b. A wildcard-capable backend (ADR 0022): one set, devnum_lo from the event
 * ---------------------------------------------------------------------------
 */

/* caps.filter_wildcard_dev collapses the sweep to one set of one filter with
 * wild_last set, and the window is otherwise the ordinary search window. */
ZTEST(radiant_search, test_wildcard_capability_is_one_set)
{
	fake_radio_caps_mut()->filter_wildcard_dev = true;
	bring_up(false);

	zassert_equal(1u, radiant_search_sets(&g_s));
	zassert_equal(1u, radiant_search_filters_per_window(&g_s));
	zassert_equal((uint64_t)g_s.cfg.dwell_us, radiant_search_sweep_us(&g_s));
	zassert_equal(0u, radiant_search_set_for_devnum(&g_s, 0x1234u));
	zassert_equal(0u, radiant_search_set_for_devnum(&g_s, 0x00FFu));

	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_SCAN, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(1u, g_w.n_filters);
	zassert_true(g_w.filters[0].wild_last);
	zassert_equal(RADIANT_FRAME_ADDR_LEN_SEARCH, g_w.filters[0].addr_len);
	zassert_equal(0u, g_w.set_index);
	win_run();

	/* Every later window is the same set. */
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(0u, g_w.set_index);
	win_run();
	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* The whole point: one dwell hears devices whose low bytes would sit in
 * different sets of the 32-set sweep, and each is reported under its own
 * device number - which only works if devnum_lo comes from the received
 * byte (evt.wild_value), not from a table of filters. */
ZTEST(radiant_search, test_wildcard_scan_reports_every_device_in_one_dwell)
{
	static const uint16_t devs[] = { 0x0510u, 0x06F3u, 0xCC09u, 0x00FFu };
	uint8_t frame[ARRAY_SIZE(devs)][FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len[ARRAY_SIZE(devs)];
	bool seen[ARRAY_SIZE(devs)] = { false };
	const struct radiant_search_stats *st;

	fake_radio_caps_mut()->filter_wildcard_dev = true;
	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_SCAN, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(RADIANT_SEARCH_OK, win_open());

	for (size_t i = 0; i < ARRAY_SIZE(devs); i++) {
		len[i] = fake_radio_build_ant_frame(frame[i], devs[i], 0x0Bu, 5u,
						    payload8);
		zassert_ok(fake_radio_air_frame(g_w.t_open + 1000u + 20000u * i,
						frame[i], len[i]));
	}
	win_run();

	zassert_equal(ARRAY_SIZE(devs), g_cap.n_acquired);
	for (uint32_t k = 0; k < g_cap.n_acquired; k++) {
		for (size_t i = 0; i < ARRAY_SIZE(devs); i++) {
			if (g_cap.res[k].id.device_number == devs[i]) {
				seen[i] = true;
			}
		}
		zassert_equal(0u, g_cap.res[k].set_index);
		zassert_equal(0u, g_cap.res[k].filter_index);
	}
	for (size_t i = 0; i < ARRAY_SIZE(devs); i++) {
		zassert_true(seen[i], "device 0x%04x", devs[i]);
	}
	/* Still a SCAN: it stays in the search. */
	zassert_true(radiant_search_is_searching(&g_s, 0u));

	st = radiant_search_get_stats(&g_s);
	zassert_equal(ARRAY_SIZE(devs), st->frames_ok);
	zassert_equal(0u, st->bad_filter_index);
	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* ACQUIRE under a wildcard: a channel that named its device number gets that
 * device and not the one heard first, and a wildcard ACQUIRE channel takes
 * the first device it hears - one frame, one ACQUIRE claim. */
ZTEST(radiant_search, test_wildcard_acquire_tie_break)
{
	struct radiant_search_id_filter want_named = { 0x06F3u, 0u, 0u };
	uint8_t f_a[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t f_b[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t n_a, n_b;

	fake_radio_caps_mut()->filter_wildcard_dev = true;
	bring_up(false);

	n_a = fake_radio_build_ant_frame(f_a, 0x0510u, 0x0Bu, 5u, payload8);
	n_b = fake_radio_build_ant_frame(f_b, 0x06F3u, 0x78u, 1u, payload8);

	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE,
				    &want_named, radiant_radio_now(),
				    RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE,
				    &want_any, radiant_radio_now(),
				    RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_ok(radiant_search_begin(&g_s, 2u, RADIANT_SEARCH_MODE_ACQUIRE,
				    &want_any, radiant_radio_now(),
				    RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_ok(fake_radio_air_frame(g_w.t_open + 1000u, f_a, n_a));
	zassert_ok(fake_radio_air_frame(g_w.t_open + 30000u, f_b, n_b));
	win_run();

	/* f_a: channel 0 does not want it; channel 1 (first wildcard) takes it,
	 * channel 2 does not get the same frame. f_b: channel 0 asked for it by
	 * number and is first in channel order. */
	zassert_equal(2u, g_cap.n_acquired);
	zassert_equal(1u, g_cap.chan[0]);
	zassert_equal(0x0510u, g_cap.res[0].id.device_number);
	zassert_equal(0u, g_cap.chan[1]);
	zassert_equal(0x06F3u, g_cap.res[1].id.device_number);
	zassert_true(radiant_search_is_searching(&g_s, 2u));
	zassert_ok(radiant_search_end(&g_s, 2u));
	end_of_test();
}

/* A frame whose CRC failed is never acquired, wildcard or not: the CRC is
 * what vouches for the device-number byte the hardware did not match. */
ZTEST(radiant_search, test_wildcard_crc_failure_is_not_a_device)
{
	struct fake_radio_air air;
	uint8_t len;
	const struct radiant_search_stats *st;

	fake_radio_caps_mut()->filter_wildcard_dev = true;
	bring_up(true);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_SCAN, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(RADIANT_SEARCH_OK, win_open());

	fake_radio_air_init(&air);
	len = fake_radio_build_ant_frame(air.bytes, 0x0510u, 0x0Bu, 5u, payload8);
	air.len = len;
	air.t_sync = g_w.t_open + 1000u;
	air.crc_bad = true;
	zassert_ok(fake_radio_air_add(&air));
	win_run();

	st = radiant_search_get_stats(&g_s);
	zassert_equal(0u, g_cap.n_acquired);
	zassert_equal(1u, st->crc_fail);
	zassert_equal(0u, st->frames_ok);
	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* Without the cap a wild_last filter is never produced, and the 32-set sweep
 * is exactly what it was (the rest of this suite runs on that preset). */
ZTEST(radiant_search, test_no_wildcard_without_the_cap)
{
	bring_up(false);
	zassert_equal(32u, radiant_search_sets(&g_s));
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_SCAN, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	for (uint8_t i = 0; i < g_w.n_filters; i++) {
		zassert_false(g_w.filters[i].wild_last);
	}
	win_run();
	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* ---------------------------------------------------------------------------
 * The window this module asks for
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_search, test_no_channel_means_no_window)
{
	struct radiant_search_window w;

	bring_up(false);

	zassert_equal(RADIANT_SEARCH_ENOENT,
		      radiant_search_window(&g_s, radiant_radio_now() + 1000u, &w));
	zassert_equal(0u, radiant_search_n_searching(&g_s));

	end_of_test();
}

ZTEST(radiant_search, test_window_shape_and_filter_addresses)
{
	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());

	/* Search uses the measured PCNF0=0 / BALEN=2 / STATLEN=12 geometry. */
	zassert_equal_ptr(radiant_frame_format(RADIANT_FRAME_CFG_SEARCH), g_w.fmt);
	zassert_equal(RADIANT_RF_INDEX_ANT_PLUS, g_w.rf_index);
	zassert_equal(8u, g_w.n_filters);
	zassert_equal(0u, g_w.set_index);
	zassert_false(g_w.from_cache);
	zassert_equal(RADIANT_SEARCH_DWELL_DEFAULT_US, (uint32_t)(g_w.t_close - g_w.t_open));
	zassert_equal(0u, g_w.flags & RADIANT_RX_STOP_ON_FIRST);

	/* Set 0 is devnum_lo 0..7, each as the on-air address A6 C5 lo. */
	for (uint8_t j = 0; j < g_w.n_filters; j++) {
		zassert_equal(3u, g_w.filters[j].addr_len);
		zassert_equal(RADIANT_NET_ADDR_ANT_PLUS_0, g_w.filters[j].addr[0]);
		zassert_equal(RADIANT_NET_ADDR_ANT_PLUS_1, g_w.filters[j].addr[1]);
		zassert_equal(j, g_w.filters[j].addr[2]);
	}

	win_run();
	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

ZTEST(radiant_search, test_window_shape_at_two_filters)
{
	fake_radio_caps_preset_rail();
	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(2u, g_w.n_filters);
	zassert_equal(0u, g_w.filters[0].addr[2]);
	zassert_equal(1u, g_w.filters[1].addr[2]);
	win_run();

	/* And the next window is the next two values, not the next eight. */
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(1u, g_w.set_index);
	zassert_equal(2u, g_w.filters[0].addr[2]);
	zassert_equal(3u, g_w.filters[1].addr[2]);
	win_run();

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/*
 * A backend whose matcher cannot separate two addresses one bit apart gets
 * the two devnum_lo values of each set spread to opposite ends of the byte.
 * Not a preference: on a CC26x2 the correlator received ZERO frames from a
 * known 4 Hz transmitter at -47 dBm when the two sync words were one bit
 * apart, vs ~20 at eight bits apart - the consecutive layout made the part
 * deaf for a whole sweep with no error anywhere. See
 * caps.min_filter_hamming_bits.
 */
static uint8_t popcount8(uint8_t v)
{
	uint8_t n = 0;

	while (v != 0u) {
		n = (uint8_t)(n + (v & 1u));
		v = (uint8_t)(v >> 1);
	}
	return n;
}

ZTEST(radiant_search, test_spread_pairs_when_the_matcher_needs_distance)
{
	/* The CC26x2 preset, long match: the 128-set geometry. */
	fake_radio_caps_preset_cc26xx_long_match(false);
	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(2u, g_w.n_filters);
	zassert_equal(0x00u, g_w.filters[0].addr[2]);
	zassert_equal(0xFFu, g_w.filters[1].addr[2]);
	win_run();

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(0x01u, g_w.filters[0].addr[2]);
	zassert_equal(0xFEu, g_w.filters[1].addr[2]);
	win_run();

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* Coverage survives the change: 128 sets still name all 256 values exactly
 * once, and the lookup the seen cache and a named-device search depend on
 * still points at the set that really carries the device. */
ZTEST(radiant_search, test_spread_pairs_still_cover_every_value_once)
{
	uint8_t seen[256] = { 0 };

	/* The CC26x2 preset, long match: the 128-set geometry. */
	fake_radio_caps_preset_cc26xx_long_match(false);
	bring_up(false);

	zassert_equal(128u, radiant_search_sets(&g_s));

	for (uint16_t set = 0; set < 128u; set++) {
		uint8_t a = (uint8_t)set;
		uint8_t b = (uint8_t)(set ^ 0xFFu);

		seen[a]++;
		seen[b]++;
		zassert_true(popcount8((uint8_t)(a ^ b)) >= 4, "set %u", (unsigned)set);
	}

	for (unsigned v = 0; v < 256u; v++) {
		zassert_equal(1u, seen[v], "0x%02X covered %u", v, (unsigned)seen[v]);
		zassert_equal((uint16_t)((v < 0x80u) ? v : (v ^ 0xFFu)),
			      radiant_search_set_for_devnum(&g_s, (uint16_t)v));
	}

	end_of_test();
}

/* The default layout is untouched, which is what keeps the nRF backend and its
 * A/B baseline exactly where they were. */
ZTEST(radiant_search, test_consecutive_pairs_when_no_distance_is_needed)
{
	fake_radio_caps_preset_rail();
	zassert_equal(0u, radiant_radio_caps_get()->min_filter_hamming_bits);
	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(0u, g_w.filters[0].addr[2]);
	zassert_equal(1u, g_w.filters[1].addr[2]);
	win_run();

	zassert_equal(1u, radiant_search_set_for_devnum(&g_s, 3u));

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* The invariant that the two configurations are two views of the same 15
 * bytes; a future format that breaks it announces itself here, not on air. */
ZTEST(radiant_search, test_crc_coverage_is_fifteen_either_way)
{
	zassert_equal(15, radiant_frame_covered_len(RADIANT_FRAME_CFG_SEARCH,
						RADIANT_FRAME_PAYLOAD_STD));
	zassert_equal(15, radiant_frame_covered_len(RADIANT_FRAME_CFG_TRACKING,
						RADIANT_FRAME_PAYLOAD_STD));
	end_of_test();
}

/* ---------------------------------------------------------------------------
 * Acquisition
 * ---------------------------------------------------------------------------
 */

/* devnum 0x01FF sits in the LAST set at eight filters (0xFF / 8 = 31), so this
 * is the worst case of the sweep and not a lucky early hit. */
#define WORST_CASE_DEVNUM 0x01FFu
#define WORST_CASE_DTYPE  0x0Bu
#define WORST_CASE_TTYPE  0x05u

ZTEST(radiant_search, test_acquires_within_one_sweep)
{
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;
	uint32_t windows;
	const struct radiant_search_stats *st;

	bring_up(false);

	len = fake_radio_build_ant_frame(frame, WORST_CASE_DEVNUM, WORST_CASE_DTYPE,
					 WORST_CASE_TTYPE, payload8);

	/* A real master: 45 frames at the measured 4.005 Hz, spanning more than
	 * a full 8.32 s sweep. Dwell > period, so every window necessarily
	 * contains a transmission - the argument for dwell = one channel
	 * period. */
	(void)fake_radio_air_master(radiant_radio_now() + 1000u, FAKE_RADIO_ANT_PERIOD_US,
				    45u, frame, len);

	zassert_ok(radiant_search_begin(&g_s, 3u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	windows = pump(radiant_search_sets(&g_s) + 1u);

	zassert_equal(1u, g_cap.n_acquired);
	zassert_true(windows <= radiant_search_sets(&g_s), "took %u windows", windows);
	zassert_equal(3u, g_cap.chan[0]);
	zassert_equal(WORST_CASE_DEVNUM, g_cap.res[0].id.device_number);
	zassert_equal(WORST_CASE_DTYPE, g_cap.res[0].id.device_type);
	zassert_equal(WORST_CASE_TTYPE, g_cap.res[0].id.trans_type);
	zassert_equal(31u, g_cap.res[0].set_index);
	zassert_equal(7u, g_cap.res[0].filter_index);

	/* The first broadcast comes with the channel ID, so the channel does not
	 * have to wait another period for data it has already heard. */
	zassert_equal(RADIANT_FRAME_PAYLOAD_STD, g_cap.res[0].frame.payload_len);
	zassert_mem_equal(payload8, g_cap.res[0].frame.payload, sizeof(payload8));
	zassert_equal(RADIANT_CTRL_BROADCAST, g_cap.res[0].frame.ctrl_byte);

	/* Acquire mode: the channel has left the search. */
	zassert_false(radiant_search_is_searching(&g_s, 3u));
	zassert_equal(0u, radiant_search_n_searching(&g_s));

	st = radiant_search_get_stats(&g_s);
	zassert_equal(1u, st->acquired);
	zassert_equal(0u, st->crc_fail);
	zassert_equal(0u, st->bad_filter_index);

	end_of_test();
}

/*
 * The same acquisition at two filters. Deliberately a device in an early set:
 * a 128-set sweep would need 128 arm records and the mock's arm log holds 64,
 * so exercising the full RAIL sweep would fail on the harness rather than on
 * the module. What matters here is that the SAME code acquires with a
 * two-filter window and a 128-set geometry, which the geometry test above
 * pins separately.
 */
ZTEST(radiant_search, test_acquires_at_two_filters)
{
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;

	fake_radio_caps_preset_rail();
	bring_up(false);

	len = fake_radio_build_ant_frame(frame, 0x0302u, 0x78u, 1u, payload8);
	(void)fake_radio_air_master(radiant_radio_now() + 1000u, FAKE_RADIO_ANT_PERIOD_US,
				    12u, frame, len);

	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	(void)pump(8u);

	zassert_equal(1u, g_cap.n_acquired);
	zassert_equal(0x0302u, g_cap.res[0].id.device_number);
	zassert_equal(1u, g_cap.res[0].set_index);
	zassert_equal(0u, g_cap.res[0].filter_index);

	end_of_test();
}

/* ---------------------------------------------------------------------------
 * 3. devnum_lo comes from the filter index and from nowhere else
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_search, test_devnum_lo_from_filter_index_not_body)
{
	struct fake_radio_air air;
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(0u, g_w.set_index);

	/*
	 * A frame built for device 0xBEEF (low byte 0xEF) delivered on filter
	 * slot 3 of set 0 (device_number low byte 0x03). Real silicon can't
	 * produce this pairing; it's arranged deliberately as the only
	 * construction that tells "read the filter table" apart from "read the
	 * frame". Correct answer: 0xBE03. If radiant_search.c ever parses the low
	 * byte out of the frame, this reads 0xBEEF and nothing else notices.
	 */
	len = fake_radio_build_ant_frame(frame, 0xBEEFu, 0x0Bu, 5u, payload8);

	fake_radio_air_init(&air);
	air.t_sync = g_w.t_open + 1000u;
	memcpy(air.bytes, frame, len);
	air.len = len;
	air.match = FAKE_RADIO_MATCH_INDEX;
	air.filter_index = 3u;
	zassert_ok(fake_radio_air_add(&air));

	win_run();

	zassert_equal(1u, g_cap.n_acquired);
	zassert_equal(0xBE03u, g_cap.res[0].id.device_number);
	zassert_equal(3u, g_cap.res[0].filter_index);

	end_of_test();
}

/*
 * The same recovery when the window was MERGED by the scheduler. radiant_sched.c
 * combines several channels into one hardware window, so the HAL's
 * filter_index indexes the merged array and the scheduler hands back the
 * index into the requesting channel's own filters beside the event. Reading
 * evt->filter_index directly would recover a real but wrong device number -
 * wrong, plausible, and invisible on a bench.
 */
ZTEST(radiant_search, test_merged_window_uses_the_supplied_filter_index)
{
	struct radiant_rx_event evt;
	struct radiant_search_window w;
	uint8_t body[RADIANT_FRAME_HDR_LEN_SEARCH + RADIANT_FRAME_PAYLOAD_STD];

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 2u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_ok(radiant_search_window(&g_s, radiant_radio_now() + 1000u, &w));
	zassert_equal(0u, w.set_index);
	/* No HAL operation id exists for a merged request; the scheduler routed
	 * the event to us and says so with the sentinel. */
	radiant_search_armed(&g_s, RADIANT_SEARCH_OP_EXTERNAL, w.t_open, w.t_close);

	body[0] = 0xBEu;              /* devnum_hi */
	body[1] = 0x0Bu;              /* device type */
	body[2] = 0x05u;              /* transmission type */
	body[3] = RADIANT_CTRL_BROADCAST; /* the control byte */
	memcpy(&body[4], payload8, sizeof(payload8));

	memset(&evt, 0, sizeof(evt));
	evt.op = 0x0BADBEEFu;   /* somebody else's operation id */
	evt.status = RADIANT_RADIO_STATUS_OK;
	evt.t_sync = radiant_radio_now();
	evt.t_sync_exact = true;
	evt.filter_index = 0u;  /* the MERGED index; must be ignored */
	evt.body = body;
	evt.body_len = (uint8_t)sizeof(body);
	evt.has_rssi = true;
	evt.rssi_dbm = FAKE_RADIO_RSSI_BENCH_DBM;

	radiant_search_on_rx_indexed(&g_s, &evt, 6u);

	zassert_equal(1u, g_cap.n_acquired);
	zassert_equal(0xBE06u, g_cap.res[0].id.device_number);
	zassert_not_equal(0xBE00u, g_cap.res[0].id.device_number);
	zassert_equal(0u, radiant_search_get_stats(&g_s)->late_events);

	radiant_search_on_done(&g_s, true, true, w.t_close);
	end_of_test();
}

/*
 * THE SWEEP MUST STILL ADVANCE WHEN EVERY WINDOW IS CUT SHORT.
 *
 * Regression test: a tracked slave takes the radio every 249.7 ms, so with
 * anything tracking, EVERY search window is preempted and ends
 * RADIANT_SCHED_DONE_ABORTED. Since an abort credited nothing, dwell never
 * reached dwell_us and the sweep sat on one set forever - a sensor elsewhere
 * was undiscoverable for as long as any channel tracked. Measured on air
 * 2026-08-10: a -25 dBm transmitter in set 2 was invisible to a 60 s scan.
 *
 * Driven through the EXTERNAL sentinel, exactly how radiant_api.c drives it, and
 * needing no HAL: window -> armed -> cut short.
 */
ZTEST(radiant_search, test_a_sweep_advances_even_when_every_window_is_cut_short)
{
	struct radiant_search_window w;
	radiant_time_t earliest;
	uint16_t first_set;
	int i;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	earliest = radiant_radio_now() + radiant_radio_caps_get()->min_arm_lead_us + 100u;
	zassert_ok(radiant_search_window(&g_s, earliest, &w));
	first_set = w.set_index;

	/*
	 * Each pass listens for a slice and is then cut short, which is what a
	 * tracked channel does to a search window. Bounded so a stuck sweep
	 * fails the test instead of hanging it: one dwell is 260 ms and each
	 * pass credits 20 ms, so 13 passes is the honest figure and 100 leaves
	 * room without letting a genuinely frozen sweep spin for ever.
	 */
	for (i = 0; i < 100 && w.set_index == first_set; i++) {
		radiant_time_t cut = w.t_open + 20000u;

		if (cut > w.t_close) {
			cut = w.t_close;
		}
		radiant_search_armed(&g_s, RADIANT_SEARCH_OP_EXTERNAL, w.t_open,
				 w.t_close);
		radiant_search_on_done(&g_s, false, true, cut);

		earliest = cut + radiant_radio_caps_get()->min_arm_lead_us + 100u;
		zassert_ok(radiant_search_window(&g_s, earliest, &w));
	}

	zassert_not_equal(first_set, w.set_index, "stuck on set %u", first_set);
	end_of_test();
}

/* The other half of the contract: a window that never opened must credit
 * nothing, or "credit what was listened to" drifts into "credit anything
 * asked for", and a sweep skipping a set on every refused arm loses coverage
 * silently. */
/* A caller reporting the end late must not over-credit: credit is clamped to
 * the window armed, or the sweep skips a set it never listened to. The clamp
 * was never exercised (review 2026-10-31, E1-7(c)). */
ZTEST(radiant_search, test_a_late_reported_end_credits_no_more_than_the_window)
{
	struct radiant_search_window w;
	uint32_t before;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_ok(radiant_search_window(&g_s, radiant_radio_now() +
				 radiant_radio_caps_get()->min_arm_lead_us + 100u, &w));
	before = radiant_search_dwell_remaining(&g_s);
	zassert_true(before > 20000u, NULL);

	radiant_search_armed(&g_s, RADIANT_SEARCH_OP_EXTERNAL, w.t_open,
			     w.t_open + 20000u);
	/* Late, but inside the reclaim distance: further out it is a chunk
	 * A9-3 reclaimed, which credits nothing at all (see
	 * test_a_reclaimed_chunk_credits_no_dwell). */
	radiant_search_on_done(&g_s, false, true,
			       w.t_open + 20000u + RADIANT_SCHED_ARMED_STALE_US);

	zassert_equal(before - 20000u, radiant_search_dwell_remaining(&g_s));
	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

ZTEST(radiant_search, test_a_window_that_never_opened_credits_nothing)
{
	struct radiant_search_window w;
	radiant_time_t earliest;
	uint16_t first_set;
	int i;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	earliest = radiant_radio_now() + radiant_radio_caps_get()->min_arm_lead_us + 100u;
	zassert_ok(radiant_search_window(&g_s, earliest, &w));
	first_set = w.set_index;

	for (i = 0; i < 20; i++) {
		radiant_search_armed(&g_s, RADIANT_SEARCH_OP_EXTERNAL, w.t_open,
				 w.t_close);
		/* Never armed: MISSED or FAILED, and ended_at is meaningless. */
		radiant_search_on_done(&g_s, false, false, w.t_close);

		zassert_ok(radiant_search_window(&g_s, earliest, &w));
		zassert_equal(first_set, w.set_index, "skipped set %u", first_set);
	}
	end_of_test();
}

/* stats.bad_filter_index has no test: the mock cannot produce an index
 * outside the window's filter array, so it's only reachable from a real
 * backend that miscounted. The guard stays in radiant_search.c to avoid
 * indexing filter_lo[] past the array end, and the counter stays so the
 * bench sees it if it ever happens. */

/* ---------------------------------------------------------------------------
 * 2. Noise never acquires
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_search, test_noise_with_bad_crc_never_acquires)
{
	const struct radiant_search_stats *st;
	uint32_t queued;

	/* CRC failures reported, which is the only way the module can be shown
	 * to receive them and still refuse to act. */
	bring_up(true);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	/* Spike B measured 19, 22, 27 CRC failures per 15 s window with eight
	 * 3-byte matchers armed, TX off - about 1.4/s. Thirty over three dwells
	 * matches that rate, with no transmitter here at all. */
	queued = fake_radio_air_noise(radiant_radio_now() + 1000u,
				      radiant_radio_now() + 3u * RADIANT_SEARCH_DWELL_DEFAULT_US,
				      30u, FAKE_RADIO_RSSI_NOISE_DBM);
	zassert_equal(30u, queued);

	(void)pump(4u);

	st = radiant_search_get_stats(&g_s);
	zassert_true(st->crc_fail > 0u);
	zassert_equal(0u, st->frames_ok);
	zassert_equal(0u, st->acquired);
	zassert_equal(0u, g_cap.n_acquired);
	zassert_equal(0u, radiant_search_seen_count(&g_s, radiant_radio_now()));
	zassert_true(radiant_search_is_searching(&g_s, 0u));

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* And with reporting off - the default - the module never even sees them, which
 * is what keeps a search window cheap. */
ZTEST(radiant_search, test_noise_is_suppressed_by_default)
{
	const struct radiant_search_stats *st;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	(void)fake_radio_air_noise(radiant_radio_now() + 1000u,
				   radiant_radio_now() + 2u * RADIANT_SEARCH_DWELL_DEFAULT_US,
				   20u, FAKE_RADIO_RSSI_NOISE_DBM);

	(void)pump(3u);

	st = radiant_search_get_stats(&g_s);
	zassert_equal(0u, st->crc_fail);
	zassert_equal(0u, g_cap.n_acquired);
	zassert_true(fake_radio_stats()->crc_fail_suppressed > 0u);

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* A real transmitter buried in noise is still acquired: the CRC gate rejects
 * the noise without rejecting the signal. */
ZTEST(radiant_search, test_signal_is_found_through_noise)
{
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;

	bring_up(true);

	/* devnum_lo 0x02 -> set 0, so this needs only the first window. */
	len = fake_radio_build_ant_frame(frame, 0x0402u, 0x0Bu, 5u, payload8);
	(void)fake_radio_air_master(radiant_radio_now() + 1000u, FAKE_RADIO_ANT_PERIOD_US,
				    4u, frame, len);
	(void)fake_radio_air_noise(radiant_radio_now() + 1500u,
				   radiant_radio_now() + RADIANT_SEARCH_DWELL_DEFAULT_US,
				   12u, FAKE_RADIO_RSSI_NOISE_DBM);

	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	(void)pump(2u);

	zassert_equal(1u, g_cap.n_acquired);
	zassert_equal(0x0402u, g_cap.res[0].id.device_number);
	zassert_true(radiant_search_get_stats(&g_s)->crc_fail > 0u);
	/* The RSSI column is what separates the two by ~70 dB on the bench. */
	zassert_equal(FAKE_RADIO_RSSI_BENCH_DBM, g_cap.res[0].rssi_dbm);

	end_of_test();
}

/* ---------------------------------------------------------------------------
 * 4. One sweep serves every searching channel
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_search, test_one_window_serves_several_channels)
{
	struct radiant_search_id_filter want_pwr = { 0u, 0x0Bu, 0u };
	struct radiant_search_id_filter want_hrm = { 0u, 0x78u, 0u };
	uint8_t f_pwr[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t f_hrm[FAKE_RADIO_AIR_FRAME_MAX];
	uint32_t arms_before;
	uint8_t n_pwr, n_hrm;

	bring_up(false);

	/* Two sensors whose low bytes share set 2 at eight filters: 0x10 and
	 * 0x13 both divide to 2. One window, two masters, two channels. */
	n_pwr = fake_radio_build_ant_frame(f_pwr, 0x0510u, 0x0Bu, 5u, payload8);
	n_hrm = fake_radio_build_ant_frame(f_hrm, 0x0613u, 0x78u, 1u, payload8);

	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_pwr,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE, &want_hrm,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(2u, radiant_search_n_searching(&g_s));

	/* Walk the sweep to set 2 with nothing on the air. */
	while (true) {
		zassert_equal(RADIANT_SEARCH_OK, win_open());
		if (g_w.set_index == 2u) {
			break;
		}
		win_run();
	}

	arms_before = fake_radio_arm_count();

	zassert_ok(fake_radio_air_frame(g_w.t_open + 1000u, f_pwr, n_pwr));
	zassert_ok(fake_radio_air_frame(g_w.t_open + 2000u, f_hrm, n_hrm));
	win_run();

	zassert_equal(2u, g_cap.n_acquired);
	zassert_equal(arms_before, fake_radio_arm_count());
	zassert_equal(g_cap.at_window[0], g_cap.at_window[1]);

	/* Each channel got its own sensor, matched on device type. */
	zassert_equal(0u, g_cap.chan[0]);
	zassert_equal(0x0510u, g_cap.res[0].id.device_number);
	zassert_equal(1u, g_cap.chan[1]);
	zassert_equal(0x0613u, g_cap.res[1].id.device_number);

	zassert_equal(0u, radiant_search_n_searching(&g_s));
	end_of_test();
}

/* A channel whose filter does not match must not be handed somebody else's
 * sensor. The other half of the same mechanism. */
ZTEST(radiant_search, test_a_channel_only_gets_what_it_asked_for)
{
	struct radiant_search_id_filter want_hrm = { 0u, 0x78u, 0u };
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_hrm,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	len = fake_radio_build_ant_frame(frame, 0x0703u, 0x0Bu, 5u, payload8);
	zassert_ok(fake_radio_air_frame(g_w.t_open + 1000u, frame, len));
	win_run();

	zassert_equal(0u, g_cap.n_acquired);
	/* The frame was still decoded, and the cache still learned the device -
	 * which is what makes a later search for it fast. */
	zassert_equal(1u, radiant_search_get_stats(&g_s)->frames_ok);
	zassert_equal(1u, radiant_search_seen_count(&g_s, radiant_radio_now()));
	zassert_true(radiant_search_is_searching(&g_s, 0u));

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/*
 * Two wildcard ACQUIRE channels both match the same frame, as several
 * simultaneous "find any device" channels do during a multi-sensor pairing
 * session. The frame must claim only one; the other keeps searching for the
 * NEXT device. Before the fix, id_match()'s all-zero wildcard matched both
 * and handle_ok() offered the acquisition to each in turn, so one frame
 * emptied every wildcard channel at once.
 */
ZTEST(radiant_search, test_a_frame_claims_only_one_wildcard_acquire_channel)
{
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(2u, radiant_search_n_searching(&g_s));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	len = fake_radio_build_ant_frame(frame, 0x0703u, 0x78u, 1u, payload8);
	zassert_ok(fake_radio_air_frame(g_w.t_open + 1000u, frame, len));
	win_run();

	zassert_equal(1u, g_cap.n_acquired);
	zassert_equal(0u, g_cap.chan[0]);
	zassert_equal(0x0703u, g_cap.res[0].id.device_number);

	zassert_equal(1u, radiant_search_n_searching(&g_s));
	zassert_false(radiant_search_is_searching(&g_s, 0u));
	zassert_true(radiant_search_is_searching(&g_s, 1u));

	zassert_ok(radiant_search_end(&g_s, 1u));
	end_of_test();
}

/* ---------------------------------------------------------------------------
 * Slot-opener gate (TODO.md, "Acquisition and re-anchor accept any control
 * byte"). An ACQUIRE claim anchors the channel's slot clock on the frame, so
 * only a frame that opens the master's slot may make it: a slave reply (0x02)
 * or an ACK sits 2.19 ms into the period, an in-slot burst packet a burst step
 * past it. SCAN reports everything.
 * ---------------------------------------------------------------------------
 */

/* Air device 0x0703 (set 0) with the given control byte at t. */
static void air_ctrl(radiant_time_t t, uint8_t ctrl)
{
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len = fake_radio_build_ant_frame(frame, 0x0703u, 0x78u, 1u,
						 payload8);

	frame[6] = ctrl;
	zassert_ok(fake_radio_air_frame(t, frame, len), "ctrl 0x%02x", ctrl);
}

ZTEST(radiant_search, test_acquire_does_not_claim_on_a_non_opener)
{
	static const uint8_t ctrls[] = {
		RADIANT_CTRL_SLAVE_BROADCAST, /* 0x02 */
		RADIANT_CTRL_ACK_LAST_SEQ0,   /* 0xE2 */
		RADIANT_CTRL_BURST_LAST_SEQ0, /* 0xA2 */
		RADIANT_CTRL_BURST_SEQ0,      /* 0x82 */
		/* The slot bit with no master's message kind (b7 clear, b6
		 * and/or b5 set): RADIANT_MSG_UNKNOWN, never transmitted.
		 * radiant_ctrl_is_slot_opener() alone passed these. */
		0x2Au,
		0x4Au,
		0x6Au,
	};
	const struct radiant_search_stats *st;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_SCAN, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	for (size_t i = 0; i < ARRAY_SIZE(ctrls); i++) {
		air_ctrl(g_w.t_open + 1000u + 10000u * i, ctrls[i]);
	}
	win_run();

	/* The SCAN channel got every frame; the ACQUIRE channel none. */
	zassert_equal(ARRAY_SIZE(ctrls), g_cap.n_acquired);
	for (uint32_t k = 0; k < g_cap.n_acquired; k++) {
		zassert_equal(1u, g_cap.chan[k], "frame %u went to channel %u",
			      k, g_cap.chan[k]);
		zassert_equal(ctrls[k], g_cap.res[k].frame.ctrl_byte);
	}
	zassert_true(radiant_search_is_searching(&g_s, 0u),
		     "the ACQUIRE channel left the search on a non-opener");

	st = radiant_search_get_stats(&g_s);
	zassert_equal(ARRAY_SIZE(ctrls), st->frames_ok);
	zassert_equal(ARRAY_SIZE(ctrls), st->non_opener_skipped);
	zassert_equal(ARRAY_SIZE(ctrls), st->scan_reports);
	zassert_equal(0u, st->acquired);

	zassert_ok(radiant_search_end(&g_s, 0u));
	zassert_ok(radiant_search_end(&g_s, 1u));
	end_of_test();
}

/* Every slot opener claims: a broadcast, a burst's first packet and
 * acknowledged data. One frame claims one wildcard channel, so three channels
 * take one opener each. */
ZTEST(radiant_search, test_acquire_claims_on_every_slot_opener)
{
	static const uint8_t ctrls[] = {
		RADIANT_CTRL_BROADCAST,       /* 0x0A */
		RADIANT_CTRL_BURST_OPEN_SEQ0, /* 0x8A */
		RADIANT_CTRL_ACK_DATA_OPEN,   /* 0xAA */
	};

	bring_up(false);
	for (uint8_t c = 0u; c < ARRAY_SIZE(ctrls); c++) {
		zassert_ok(radiant_search_begin(&g_s, c, RADIANT_SEARCH_MODE_ACQUIRE,
					    &want_any, radiant_radio_now(),
					    RADIANT_SEARCH_TIMEOUT_NONE));
	}

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	for (size_t i = 0; i < ARRAY_SIZE(ctrls); i++) {
		air_ctrl(g_w.t_open + 1000u + 10000u * i, ctrls[i]);
	}
	win_run();

	zassert_equal(ARRAY_SIZE(ctrls), g_cap.n_acquired);
	for (uint32_t k = 0; k < g_cap.n_acquired; k++) {
		zassert_equal(k, g_cap.chan[k]);
		zassert_equal(ctrls[k], g_cap.res[k].frame.ctrl_byte);
	}
	zassert_equal(0u, radiant_search_n_searching(&g_s));
	zassert_equal(0u, radiant_search_get_stats(&g_s)->non_opener_skipped);
	end_of_test();
}

/* An ACK heard first spends neither the frame's one ACQUIRE claim nor a permit
 * call: the opener after it in the same dwell is what channel 0 acquires on,
 * and channel 1 keeps searching. */
ZTEST(radiant_search, test_a_non_opener_leaves_the_claim_for_the_opener)
{
	const struct radiant_search_stats *st;

	bring_up_with(false, &search_cbs_permit);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	air_ctrl(g_w.t_open + 1000u, RADIANT_CTRL_ACK_LAST_SEQ0);
	air_ctrl(g_w.t_open + 20000u, RADIANT_CTRL_BROADCAST);
	win_run();

	zassert_equal(1u, g_cap.n_acquired);
	zassert_equal(0u, g_cap.chan[0]);
	zassert_equal(RADIANT_CTRL_BROADCAST, g_cap.res[0].frame.ctrl_byte,
		      "acquired on the ACK, 2.19 ms off the master's grid");
	zassert_false(radiant_search_is_searching(&g_s, 0u));
	zassert_true(radiant_search_is_searching(&g_s, 1u));

	st = radiant_search_get_stats(&g_s);
	/* The ACK was offered to both wildcard channels and both skipped it. */
	zassert_equal(2u, st->non_opener_skipped);
	zassert_equal(1u, st->acquired);
	zassert_equal(1u, g_permit.n_calls, "the ACK reached the permit callback");

	zassert_ok(radiant_search_end(&g_s, 1u));
	end_of_test();
}

/* The pairing bit rides on the on-air device type, and a search must match
 * through it while still reporting it. */
ZTEST(radiant_search, test_pairing_bit_matches_and_survives)
{
	struct radiant_search_id_filter want_pwr = { 0u, 0x0Bu, 0u };
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_pwr,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	len = fake_radio_build_ant_frame(frame, 0x0804u,
					 (uint8_t)(0x0Bu | RADIANT_DEVICE_TYPE_PAIRING_BIT),
					 5u, payload8);
	zassert_ok(fake_radio_air_frame(g_w.t_open + 1000u, frame, len));
	win_run();

	zassert_equal(1u, g_cap.n_acquired);
	zassert_equal((uint8_t)(0x0Bu | RADIANT_DEVICE_TYPE_PAIRING_BIT),
		      g_cap.res[0].id.device_type);

	end_of_test();
}

/* ---------------------------------------------------------------------------
 * 5. The seen cache
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_search, test_seen_cache_reacquires_in_one_window)
{
	struct radiant_search_id_filter want_pwr = { 0u, 0x0Bu, 0u };
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;
	uint32_t first_windows;
	const struct radiant_search_stats *st;

	bring_up(false);

	/* devnum_lo 0xA1 -> set 20 at eight filters: far enough into the sweep
	 * that the difference between steered and unsteered is unmistakable. */
	len = fake_radio_build_ant_frame(frame, 0x09A1u, 0x0Bu, 5u, payload8);
	(void)fake_radio_air_master(radiant_radio_now() + 1000u, FAKE_RADIO_ANT_PERIOD_US,
				    40u, frame, len);

	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_pwr,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	first_windows = pump(radiant_search_sets(&g_s) + 1u);

	zassert_equal(1u, g_cap.n_acquired);
	zassert_equal(20u, g_cap.res[0].set_index);
	zassert_true(first_windows >= 20u);
	zassert_false(g_cap.res[0].from_cache);
	zassert_equal(1u, radiant_search_seen_count(&g_s, radiant_radio_now()));

	/* The sensor drops and the channel searches again. Same filter, no
	 * device number named - the cache is the only thing that can steer. */
	fake_radio_air_clear();
	(void)fake_radio_air_master(radiant_radio_now() + 1000u, FAKE_RADIO_ANT_PERIOD_US,
				    8u, frame, len);

	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_pwr,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_true(g_w.from_cache);
	zassert_equal(20u, g_w.set_index);
	win_run();

	zassert_equal(2u, g_cap.n_acquired);
	zassert_true(g_cap.res[1].from_cache);

	st = radiant_search_get_stats(&g_s);
	zassert_equal(1u, st->cache_acquires);
	zassert_true(st->cache_steers >= 1u);

	end_of_test();
}

/* A channel that names its device number knows devnum_lo outright, so the same
 * queue-jump applies with no cache involved at all. */
ZTEST(radiant_search, test_named_device_number_steers_directly)
{
	struct radiant_search_id_filter want_one = { 0x09A1u, 0u, 0u };

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_one,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(20u, g_w.set_index);
	zassert_true(g_w.from_cache);
	zassert_equal(0xA1u, g_w.filters[1].addr[2]);
	win_run();

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

#if RADIANT_SEARCH_STEER_ENTRIES == 1
/* Only radiant.unit.steer_one: the queue holds the first named device's set and
 * drops the second's, which then waits for the round robin. */
ZTEST(radiant_search, test_a_full_steer_queue_drops_the_next_steer)
{
	struct radiant_search_id_filter first = { 0x09A1u, 0u, 0u };
	struct radiant_search_id_filter second = { 0x0951u, 0u, 0u };

	bring_up(false);
	/* Two different sets, so the second push meets a full queue and is not
	 * folded into the first as a duplicate. */
	zassert_equal(20u, radiant_search_set_for_devnum(&g_s, first.device_number));
	zassert_equal(10u, radiant_search_set_for_devnum(&g_s, second.device_number));
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &first,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE, &second,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	/* A wildcard, so that there is a round robin of every set. */
	zassert_ok(radiant_search_begin(&g_s, 2u, RADIANT_SEARCH_MODE_SCAN, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(1u, g_s.n_steer);

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(20u, g_w.set_index);
	zassert_true(g_w.from_cache);
	zassert_equal(0u, g_s.n_steer);
	win_run();

	/* The round robin's first set, not the second device's. */
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_false(g_w.from_cache, "the dropped steer was taken");
	zassert_equal(0u, g_w.set_index);
	win_run();

	zassert_ok(radiant_search_end(&g_s, 0u));
	zassert_ok(radiant_search_end(&g_s, 1u));
	zassert_ok(radiant_search_end(&g_s, 2u));
	end_of_test();
}

/* A revisit that meets the full queue stays due: the channel's gap must not
 * double for a visit it never got. */
ZTEST(radiant_search, test_a_dropped_revisit_is_retried_at_the_next_set)
{
	struct radiant_search_id_filter first = { 0x09A1u, 0u, 0u };
	struct radiant_search_id_filter second = { 0x0951u, 0u, 0u };
	/* Steer, round robin (both due, second dropped), first's revisit, round
	 * robin (second's retry), second's revisit. */
	static const uint16_t set[] = { 20u, 0u, 20u, 1u, 10u };
	static const bool steered[] = { true, false, true, false, true };

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &first,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE, &second,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	/* A wildcard: without one nothing is revisited. */
	zassert_ok(radiant_search_begin(&g_s, 2u, RADIANT_SEARCH_MODE_SCAN, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	for (uint32_t i = 0u; i < ARRAY_SIZE(set); i++) {
		zassert_equal(RADIANT_SEARCH_OK, win_open());
		zassert_equal(set[i], g_w.set_index, "window %u", i);
		zassert_equal(steered[i], g_w.from_cache, "window %u", i);
		win_run();
	}

	zassert_ok(radiant_search_end(&g_s, 0u));
	zassert_ok(radiant_search_end(&g_s, 1u));
	zassert_ok(radiant_search_end(&g_s, 2u));
	end_of_test();
}
#endif

/*
 * Revisits. A single steered dwell holds about one transmission of a 4 Hz
 * master, so on a lossy link one lost packet used to cost a whole sweep (8.3 s)
 * before the round robin came back to the set - measured in two Zwift captures
 * as 5.75 / 8.0 / 8.25 / 16.25 s FE-C outages. These assert the SCHEDULE, not
 * only the outcome: the round robin reaches every set eventually, so an
 * outcome-only test passes on the bug.
 */

/* Run n windows on an empty air and record, for each steered visit of target
 * after the first window, how many round-robin windows preceded it since the
 * last visit of target (steered or natural). Returns how many gaps were
 * recorded. seen[] marks the sets the round robin reached, if non-NULL. */
static uint32_t revisit_gaps(uint16_t target, uint32_t n_windows, uint32_t *gaps,
			     uint32_t max_gaps, bool *seen)
{
	uint32_t n_gaps = 0u;
	uint32_t rr_since = 0u;

	for (uint32_t i = 0u; i < n_windows; i++) {
		zassert_equal(RADIANT_SEARCH_OK, win_open(), "window %u", i);
		if (seen != NULL) {
			seen[g_w.set_index] = true;
		}
		if (g_w.set_index == target) {
			if (g_w.from_cache && i > 0u && n_gaps < max_gaps) {
				gaps[n_gaps++] = rr_since;
			}
			rr_since = 0u;
		} else if (!g_w.from_cache) {
			rr_since++;
		}
		win_run();
	}
	return n_gaps;
}

ZTEST(radiant_search, test_a_named_search_revisits_its_set_with_backoff)
{
	struct radiant_search_id_filter want_one = { 0x09A1u, 0u, 0u };
	static const uint32_t expect[] = { 1u, 2u, 4u, 8u };
	bool seen[RADIANT_SEARCH_LO_VALUES];
	uint32_t gaps[8];
	uint32_t n_gaps;
	uint16_t target;
	uint16_t n_sets;

	bring_up(false);
	/* Derived, not hard-coded: with complement pairing the same device
	 * lands in a different set. */
	target = radiant_search_set_for_devnum(&g_s, 0x09A1u);
	n_sets = radiant_search_sets(&g_s);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_one,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	/* A wildcard beside it: without one there is no full sweep to share. */
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_SCAN, &want_any,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(target, g_w.set_index);
	zassert_true(g_w.from_cache);
	win_run();

	/* One sweep plus the four revisits is enough to see every set: the
	 * revisits delay coverage, they never displace it. */
	memset(seen, 0, sizeof(seen));
	n_gaps = revisit_gaps(target, (uint32_t)n_sets + ARRAY_SIZE(expect), gaps,
			      ARRAY_SIZE(gaps), seen);
	for (uint16_t k = 0u; k < n_sets; k++) {
		zassert_true(seen[k], "set %u uncovered", k);
	}

	zassert_true(n_gaps >= ARRAY_SIZE(expect), "%u revisits of set %u", n_gaps, target);
	for (uint32_t i = 0u; i < ARRAY_SIZE(expect); i++) {
		zassert_equal(expect[i], gaps[i],
			      "revisit %u: %u sets, want %u",
			      i, gaps[i], expect[i]);
	}

	zassert_ok(radiant_search_end(&g_s, 0u));
	zassert_ok(radiant_search_end(&g_s, 1u));
	end_of_test();
}

/* Run n windows on an empty air; every one must be on set a or set b. Returns
 * how many were on a. */
static uint32_t windows_on(uint16_t a, uint16_t b, uint32_t n)
{
	uint32_t on_a = 0u;

	for (uint32_t i = 0u; i < n; i++) {
		zassert_equal(RADIANT_SEARCH_OK, win_open(), "window %u", i);
		zassert_true(g_w.set_index == a || g_w.set_index == b,
			     "window %u on set %u, which nobody wants", i, g_w.set_index);
		on_a += (g_w.set_index == a) ? 1u : 0u;
		win_run();
	}
	return on_a;
}

/*
 * Nobody searches for "any device", so a dwell on another set cannot hear a
 * wanted one. Bench 2026-12-29: a CH572 light (256 sets) took 8-11 s to find
 * its main light again, and up to 51 s, with the revisits backing off.
 */
ZTEST(radiant_search, test_a_named_only_search_stays_on_its_set)
{
	struct radiant_search_id_filter want_one = { 0x09A1u, 0u, 0u };
	uint16_t target;

	bring_up(false);
	target = radiant_search_set_for_devnum(&g_s, want_one.device_number);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_one,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	(void)windows_on(target, target, radiant_search_sets(&g_s) + 2u);
	/* A pass still lasts n_sets dwells: the first window was the steer. */
	zassert_equal(1u, radiant_search_get_stats(&g_s)->sweeps);
	zassert_ok(radiant_search_end(&g_s, 0u));

	/* The same for a background scan that names its device. */
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_SCAN, &want_one,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	(void)windows_on(target, target, 8u);
	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

ZTEST(radiant_search, test_named_only_channels_take_turns)
{
	struct radiant_search_id_filter a = { 0x09A1u, 0u, 0u };
	struct radiant_search_id_filter b = { 0x0951u, 0u, 0u };
	struct radiant_search_id_filter a2 = { 0x33A1u, 0u, 0u };
	uint16_t sa;
	uint16_t sb;

	bring_up(false);
	sa = radiant_search_set_for_devnum(&g_s, a.device_number);
	sb = radiant_search_set_for_devnum(&g_s, b.device_number);
	zassert_not_equal(sa, sb);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &a,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_ok(radiant_search_begin(&g_s, 3u, RADIANT_SEARCH_MODE_ACQUIRE, &b,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	(void)windows_on(sa, sb, 2u); /* the steers */
	zassert_equal(5u, windows_on(sa, sb, 10u));

	/* The first one leaves: every dwell is the other's. */
	zassert_ok(radiant_search_end(&g_s, 0u));
	(void)windows_on(sb, sb, 6u);

	/* Two devices of one set share every dwell. */
	zassert_ok(radiant_search_end(&g_s, 3u));
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &a,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE, &a2,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	(void)windows_on(sa, sa, 6u);

	zassert_ok(radiant_search_end(&g_s, 0u));
	zassert_ok(radiant_search_end(&g_s, 1u));
	end_of_test();
}

/* A wildcard joining gets every set within one pass, and the named channel's
 * revisits start from the first gap; when it leaves, the sweep narrows. */
ZTEST(radiant_search, test_a_wildcard_joining_a_named_search_restores_the_sweep)
{
	struct radiant_search_id_filter want_one = { 0x09A1u, 0u, 0u };
	bool seen[RADIANT_SEARCH_LO_VALUES];
	uint32_t gaps[2];
	uint16_t target;
	uint16_t n_sets;

	bring_up(false);
	target = radiant_search_set_for_devnum(&g_s, want_one.device_number);
	n_sets = radiant_search_sets(&g_s);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_one,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	(void)windows_on(target, target, 12u);

	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_SCAN, &want_any,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	memset(seen, 0, sizeof(seen));
	zassert_true(revisit_gaps(target, (uint32_t)n_sets + 6u, gaps, ARRAY_SIZE(gaps),
				  seen) >= 2u);
	zassert_equal(1u, gaps[0]);
	zassert_equal(2u, gaps[1]);
	for (uint16_t k = 0u; k < n_sets; k++) {
		zassert_true(seen[k], "set %u uncovered", k);
	}

	zassert_ok(radiant_search_end(&g_s, 1u));
	(void)windows_on(target, target, 6u);
	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

ZTEST(radiant_search, test_a_named_search_that_misses_its_first_dwell_still_reacquires_fast)
{
	struct radiant_search_id_filter want_one = { 0x09A1u, 0u, 0u };
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;
	uint32_t windows;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_one,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	/* The steered window opens and the master's packet in it is lost: the
	 * device only starts airing once that dwell is over. */
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_true(g_w.from_cache);
	len = fake_radio_build_ant_frame(frame, 0x09A1u, 0x11u, 5u, payload8);
	(void)fake_radio_air_master(g_w.t_close + 1000u, FAKE_RADIO_ANT_PERIOD_US, 200u,
				    frame, len);
	win_run();
	zassert_equal(0u, g_cap.n_acquired);

	windows = 1u;
	while (g_cap.n_acquired == 0u && windows < 2u * radiant_search_sets(&g_s)) {
		zassert_equal(RADIANT_SEARCH_OK, win_open());
		win_run();
		windows++;
	}

	zassert_equal(1u, g_cap.n_acquired);
	zassert_true(windows <= 4u, "reacquired after %u windows", windows);

	fake_radio_air_clear();
	end_of_test();
}

ZTEST(radiant_search, test_a_seen_cache_search_also_revisits)
{
	struct radiant_search_id_filter want_pwr = { 0u, 0x0Bu, 0u };
	struct radiant_channel_id id = { 0x09A1u, 0x0Bu, 5u };
	static const uint32_t expect[] = { 1u, 2u, 4u };
	uint32_t gaps[8];
	uint32_t n_gaps;
	uint16_t target;

	bring_up(false);
	target = radiant_search_set_for_devnum(&g_s, id.device_number);
	radiant_search_seen_note(&g_s, &id, radiant_radio_now());

	/* A wildcard ACQUIRE channel: radiant re-widens a dropped wildcard
	 * channel, so the seen hit is its only route back to the sensor. */
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_pwr,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(target, g_w.set_index);
	zassert_true(g_w.from_cache);
	win_run();

	n_gaps = revisit_gaps(target, 12u, gaps, ARRAY_SIZE(gaps), NULL);
	zassert_true(n_gaps >= ARRAY_SIZE(expect), "%u revisits", n_gaps);
	for (uint32_t i = 0u; i < ARRAY_SIZE(expect); i++) {
		zassert_equal(expect[i], gaps[i], "revisit %u after %u sets", i, gaps[i]);
	}

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* Regression guard rather than a reproduction (HEAD had no revisits to stop):
 * once the channel leaves, its set must go back to being an ordinary slot in
 * the round robin, or an absent sensor would tax the sweep forever. */
ZTEST(radiant_search, test_revisits_stop_when_the_search_ends)
{
	struct radiant_search_id_filter want_one = { 0x09A1u, 0u, 0u };
	uint16_t target;
	uint16_t n_sets;
	uint32_t visits = 0u;

	bring_up(false);
	target = radiant_search_set_for_devnum(&g_s, 0x09A1u);
	n_sets = radiant_search_sets(&g_s);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_one,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	/* A wildcard on another channel keeps the sweep running. */
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	/* Steer, one round-robin set, first revisit: nothing left queued. */
	zassert_equal(3u, pump(3u));
	zassert_ok(radiant_search_end(&g_s, 0u));

	/* One sweep: the mock's arm log holds 64 windows, not two sweeps. */
	for (uint16_t i = 0u; i < n_sets; i++) {
		zassert_equal(RADIANT_SEARCH_OK, win_open());
		if (g_w.set_index == target) {
			zassert_false(g_w.from_cache, "set %u steered", target);
			visits++;
		}
		win_run();
	}
	zassert_equal(1u, visits, "visits to set %u", target);

	zassert_ok(radiant_search_end(&g_s, 1u));
	end_of_test();
}

/* A SCAN never ends, so one steered dwell and then the round robin would leave
 * it deaf to the device it names for all but one dwell of a sweep. */
ZTEST(radiant_search, test_named_scans_keep_the_sweep_on_their_set)
{
	struct radiant_search_id_filter want_one = { 0x09A1u, 0u, 0u };
	struct radiant_search_id_filter want_near = { 0x0AA2u, 0u, 0u }; /* the same set */
	uint32_t other = 0u;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_SCAN, &want_one,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_SCAN, &want_near,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	for (uint32_t i = 0u; i < 6u; i++) {
		zassert_equal(RADIANT_SEARCH_OK, win_open());
		zassert_equal(20u, g_w.set_index, "window %u on set %u", i, g_w.set_index);
		win_run();
	}

	/* A search beside them needs the sweep: every set has its turn again. */
	zassert_ok(radiant_search_begin(&g_s, 2u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	for (uint32_t i = 0u; i < 33u; i++) {
		zassert_equal(RADIANT_SEARCH_OK, win_open());
		other |= 1u << g_w.set_index;
		win_run();
	}
	zassert_equal(UINT32_MAX, other, "sets visited 0x%08x", other);

	zassert_ok(radiant_search_end(&g_s, 0u));
	zassert_ok(radiant_search_end(&g_s, 1u));
	zassert_ok(radiant_search_end(&g_s, 2u));
	end_of_test();
}

/* A bike light that lost its main light and scans for the group sync beacon
 * too (docs/device-profiles.md 3.21), on a radio that matches one address at
 * a time. Both are named and on one frequency, so they take turns and the
 * main is back within seconds. The scan is open all the time here; in the
 * light it is for 1.1 s in 5 or 20 s. Limit 5 s, as on the bench. */
ZTEST(radiant_search, test_a_beacon_scan_does_not_hold_up_a_lost_main)
{
	const struct radiant_search_id_filter main_light = { 0x1389u, 0x24u, 0u };
	const struct radiant_search_id_filter beacon = { 0x5247u, 0x68u, 0u };
	const uint32_t msg_us = 124634u;
	uint32_t x = 0x2545F491u;
	uint32_t worst[2] = {0};
	uint32_t sum[2] = {0};
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len = fake_radio_build_ant_frame(frame, 0x1389u, 0x24u, 0x76u, payload8);

	for (uint32_t run = 0u; run < 200u; run++) {
		const bool scan = (run & 1u) != 0u;
		radiant_time_t t0;
		uint32_t ms;

		fake_radio_reset();
		fake_radio_caps_preset_nrf_long_match();
		fake_radio_caps_mut()->max_filters = 1u;
		bring_up(false);
		zassert_equal(256u, radiant_search_sets(&g_s));
		t0 = radiant_radio_now();
		if (scan) {
			zassert_ok(radiant_search_begin(&g_s, 3u, RADIANT_SEARCH_MODE_SCAN, &beacon,
							t0, RADIANT_SEARCH_TIMEOUT_NONE));
		}
		zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE, &main_light,
						t0, RADIANT_SEARCH_TIMEOUT_NONE));
		/* The main's messages, at any phase, 30 % of them lost. */
		x = x * 1664525u + 1013904223u;
		for (uint32_t k = 0u, at = 2000u + (x >> 8) % msg_us; k < 80u; k++, at += msg_us) {
			x = x * 1664525u + 1013904223u;
			if ((x >> 8) % 100u >= 30u) {
				zassert_ok(fake_radio_air_frame(t0 + at, frame, len));
			}
		}
		while (g_cap.n_acquired == 0u && radiant_radio_now() < t0 + 10000000u) {
			zassert_equal(RADIANT_SEARCH_OK, win_open());
			win_run();
		}
		zassert_equal(1u, g_cap.n_acquired, "run %u: not back within 10 s", run);
		zassert_equal(1u, g_cap.chan[0]);
		ms = (uint32_t)((g_cap.res[0].t_sync - t0) / 1000u);
		worst[scan] = MAX(worst[scan], ms);
		sum[scan] += ms;
		if (scan) {
			zassert_ok(radiant_search_end(&g_s, 3u));
		}
		(void)radiant_radio_disable();
	}
	TC_PRINT("a lost main: back after %u ms (worst %u); with the beacon scan %u (%u)\n",
		 sum[0] / 100u, worst[0], sum[1] / 100u, worst[1]);
	zassert_true(worst[1] <= 5000u, "%u ms", worst[1]);
}

ZTEST(radiant_search, test_seen_cache_expires_at_sixty_seconds)
{
	struct radiant_search_id_filter want_pwr = { 0u, 0x0Bu, 0u };
	struct radiant_channel_id id = { 0x09A1u, 0x0Bu, 5u };
	radiant_time_t t0;

	bring_up(false);

	t0 = radiant_radio_now();
	radiant_search_seen_note(&g_s, &id, t0);
	zassert_equal(1u, radiant_search_seen_count(&g_s, t0));
	zassert_true(radiant_search_seen_lookup(&g_s, &want_pwr, t0, NULL));

	/* One microsecond inside the lifetime. */
	zassert_true(radiant_search_seen_lookup(&g_s, &want_pwr,
					    t0 + RADIANT_SEARCH_SEEN_LIFETIME_US - 1u,
					    NULL));
	/* One microsecond outside it. */
	zassert_false(radiant_search_seen_lookup(&g_s, &want_pwr,
					     t0 + RADIANT_SEARCH_SEEN_LIFETIME_US + 1u,
					     NULL));
	zassert_equal(0u, radiant_search_seen_count(&g_s,
						t0 + RADIANT_SEARCH_SEEN_LIFETIME_US + 1u));

	/* And an expired entry must not steer: the sweep starts where the round
	 * robin left it. */
	fake_radio_advance(RADIANT_SEARCH_SEEN_LIFETIME_US + 1000000u);
	radiant_search_tick(&g_s, radiant_radio_now());
	zassert_equal(0u, radiant_search_seen_count(&g_s, radiant_radio_now()));

	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_pwr,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_false(g_w.from_cache);
	zassert_equal(0u, g_w.set_index);
	win_run();

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* A sensor transmitting four times a second must not evict the other fifteen
 * entries in four seconds. */
ZTEST(radiant_search, test_seen_cache_refreshes_in_place)
{
	struct radiant_channel_id a = { 0x1111u, 0x0Bu, 5u };
	struct radiant_channel_id b = { 0x2222u, 0x78u, 1u };
	radiant_time_t t = radiant_radio_now();

	bring_up(false);

	radiant_search_seen_note(&g_s, &b, t);
	for (uint32_t i = 0; i < 64u; i++) {
		radiant_search_seen_note(&g_s, &a, t + i * 1000u);
	}
	zassert_equal(2u, radiant_search_seen_count(&g_s, t + 64000u));

	end_of_test();
}

/* ---------------------------------------------------------------------------
 * Turning a device down: cbs.permit
 *
 * Review 2026-11-05: a wildcard channel on the dongle bridge was steered, every
 * second, to a device another channel already had pinned. The search acquired
 * it within a dwell, the app refused it in acquired(), the channel had already
 * left the search, and the rebuilt search steered straight back. permit is
 * asked before anything is spent, at offer time and at steer time.
 * ---------------------------------------------------------------------------
 */

/* A refused device must not consume the frame's one ACQUIRE claim, and must
 * not take the refusing channel out of the search. Before permit existed the
 * only place to refuse was acquired(), by which point both had happened. */
ZTEST(radiant_search, test_a_refused_device_keeps_the_channel_searching_and_passes_on)
{
	uint8_t f_pinned[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t f_other[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t n_pinned, n_other;
	const struct radiant_search_stats *st;

	bring_up_with(false, &search_cbs_permit);
	deny(0u, 0x0703u);

	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	/* 0x03 is in set 0, the first window. Channel 0 is first in order and
	 * would claim it, but turns it down. */
	n_pinned = fake_radio_build_ant_frame(f_pinned, 0x0703u, 0x78u, 1u, payload8);
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(0u, g_w.set_index);
	zassert_ok(fake_radio_air_frame(g_w.t_open + 1000u, f_pinned, n_pinned));
	win_run();

	zassert_equal(1u, g_cap.n_acquired);
	zassert_equal(1u, g_cap.chan[0]);
	zassert_equal(0x0703u, g_cap.res[0].id.device_number);
	zassert_true(radiant_search_is_searching(&g_s, 0u));
	zassert_false(radiant_search_is_searching(&g_s, 1u));
	zassert_true(g_permit.n_denied >= 1u);

	st = radiant_search_get_stats(&g_s);
	zassert_equal(1u, st->permit_rejected);
	zassert_equal(1u, st->acquired);

	/* And the refusing channel is still a working search: the next device
	 * it does permit, in the next set, is its. */
	n_other = fake_radio_build_ant_frame(f_other, 0x0709u, 0x78u, 1u, payload8);
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(1u, g_w.set_index);
	zassert_ok(fake_radio_air_frame(g_w.t_open + 1000u, f_other, n_other));
	win_run();

	zassert_equal(2u, g_cap.n_acquired);
	zassert_equal(0u, g_cap.chan[1]);
	zassert_equal(0x0709u, g_cap.res[1].id.device_number);
	zassert_equal(0u, radiant_search_n_searching(&g_s));

	end_of_test();
}

/* SCAN channels are asked too: a background scan with an exclusion list must
 * not report what the list excludes. The cache still learns the device, since
 * another channel may want it. */
ZTEST(radiant_search, test_a_scan_channel_is_not_offered_a_refused_device)
{
	uint8_t f_a[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t f_b[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t n_a, n_b;
	const struct radiant_search_stats *st;

	bring_up_with(false, &search_cbs_permit);
	deny(0u, 0x0A01u);

	n_a = fake_radio_build_ant_frame(f_a, 0x0A01u, 0x0Bu, 5u, payload8);
	n_b = fake_radio_build_ant_frame(f_b, 0x0B05u, 0x78u, 1u, payload8);

	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_SCAN, &want_any,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_ok(fake_radio_air_frame(g_w.t_open + 1000u, f_a, n_a));
	zassert_ok(fake_radio_air_frame(g_w.t_open + 40000u, f_b, n_b));
	zassert_ok(fake_radio_air_frame(g_w.t_open + 90000u, f_a, n_a));
	win_run();

	zassert_equal(1u, g_cap.n_acquired);
	zassert_equal(0x0B05u, g_cap.res[0].id.device_number);
	zassert_true(radiant_search_is_searching(&g_s, 0u));

	st = radiant_search_get_stats(&g_s);
	zassert_equal(3u, st->frames_ok);
	zassert_equal(1u, st->scan_reports);
	zassert_equal(2u, st->permit_rejected);
	zassert_equal(2u, radiant_search_seen_count(&g_s, radiant_radio_now()));

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* The steer half. The cached device is the most recent match, and it is the
 * one this channel refuses - exactly the bridge's case, where the cache holds a
 * device because another channel is tracking it. The search must not be
 * pointed at it; a channel that does permit it still is. */
ZTEST(radiant_search, test_begin_does_not_steer_to_a_refused_cached_device)
{
	struct radiant_search_id_filter want_pwr = { 0u, 0x0Bu, 0u };
	struct radiant_channel_id pinned = { 0x09A1u, 0x0Bu, 5u };
	struct radiant_channel_id hit;
	uint16_t target;

	bring_up_with(false, &search_cbs_permit);
	target = radiant_search_set_for_devnum(&g_s, pinned.device_number);
	radiant_search_seen_note(&g_s, &pinned, radiant_radio_now());
	deny(0u, pinned.device_number);

	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_pwr,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_true(g_permit.n_denied >= 1u);

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_false(g_w.from_cache);
	zassert_equal(0u, g_w.set_index);
	win_run();

	/* The public lookup is unfiltered and unchanged. */
	zassert_true(radiant_search_seen_lookup(&g_s, &want_pwr, radiant_radio_now(), &hit));
	zassert_equal(pinned.device_number, hit.device_number);

	/* permit is per channel: one that has no objection is still steered. */
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE, &want_pwr,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_true(g_w.from_cache);
	zassert_equal(target, g_w.set_index);
	win_run();

	zassert_ok(radiant_search_end(&g_s, 0u));
	zassert_ok(radiant_search_end(&g_s, 1u));
	end_of_test();
}

/* Refusing the newest match does not throw the cache away: the newest match
 * the channel DOES permit is steered to instead. */
ZTEST(radiant_search, test_begin_steers_to_the_newest_permitted_cached_device)
{
	struct radiant_search_id_filter want_pwr = { 0u, 0x0Bu, 0u };
	struct radiant_channel_id older = { 0x0D42u, 0x0Bu, 5u };
	struct radiant_channel_id pinned = { 0x09A1u, 0x0Bu, 5u };
	struct radiant_channel_id hit;
	uint16_t older_set;

	bring_up_with(false, &search_cbs_permit);
	older_set = radiant_search_set_for_devnum(&g_s, older.device_number);
	zassert_not_equal(older_set, radiant_search_set_for_devnum(&g_s, pinned.device_number));

	radiant_search_seen_note(&g_s, &older, radiant_radio_now());
	fake_radio_advance(1000u);
	radiant_search_seen_note(&g_s, &pinned, radiant_radio_now());
	deny(0u, pinned.device_number);

	/* Unfiltered, the newer one wins - the precondition for this test
	 * meaning anything. */
	zassert_true(radiant_search_seen_lookup(&g_s, &want_pwr, radiant_radio_now(), &hit));
	zassert_equal(pinned.device_number, hit.device_number);

	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_pwr,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_true(g_w.from_cache);
	zassert_equal(older_set, g_w.set_index, "set %u, want %u", g_w.set_index, older_set);
	win_run();

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* No permit at all is what every caller had before: the newest cached match
 * steers, the first ACQUIRE channel claims, nothing is counted as refused. */
ZTEST(radiant_search, test_a_null_permit_changes_nothing)
{
	struct radiant_search_id_filter want_pwr = { 0u, 0x0Bu, 0u };
	struct radiant_channel_id id = { 0x09A1u, 0x0Bu, 5u };
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;

	zassert_is_null(search_cbs.permit);
	bring_up(false);
	radiant_search_seen_note(&g_s, &id, radiant_radio_now());

	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_pwr,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE, &want_pwr,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_true(g_w.from_cache);
	zassert_equal(radiant_search_set_for_devnum(&g_s, id.device_number), g_w.set_index);
	len = fake_radio_build_ant_frame(frame, id.device_number, id.device_type,
					 id.trans_type, payload8);
	zassert_ok(fake_radio_air_frame(g_w.t_open + 1000u, frame, len));
	win_run();

	zassert_equal(1u, g_cap.n_acquired);
	zassert_equal(0u, g_cap.chan[0]);
	zassert_false(radiant_search_is_searching(&g_s, 0u));
	zassert_true(radiant_search_is_searching(&g_s, 1u));
	zassert_equal(0u, radiant_search_get_stats(&g_s)->permit_rejected);
	zassert_equal(0u, g_permit.n_calls);

	zassert_ok(radiant_search_end(&g_s, 1u));
	end_of_test();
}

/* ---------------------------------------------------------------------------
 * Scan mode
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_search, test_scan_mode_reports_every_frame_and_never_leaves)
{
	uint8_t f_a[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t f_b[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t n_a, n_b;
	const struct radiant_search_stats *st;

	bring_up(false);

	/* Two different sensors in set 0 (low bytes 0x01 and 0x05). A scanning
	 * receiver wants both, and wants them repeatedly. */
	n_a = fake_radio_build_ant_frame(f_a, 0x0A01u, 0x0Bu, 5u, payload8);
	n_b = fake_radio_build_ant_frame(f_b, 0x0B05u, 0x78u, 1u, payload8);

	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_SCAN, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_ok(fake_radio_air_frame(g_w.t_open + 1000u, f_a, n_a));
	zassert_ok(fake_radio_air_frame(g_w.t_open + 40000u, f_b, n_b));
	zassert_ok(fake_radio_air_frame(g_w.t_open + 90000u, f_a, n_a));
	win_run();

	zassert_equal(3u, g_cap.n_acquired);
	zassert_true(radiant_search_is_searching(&g_s, 0u));

	st = radiant_search_get_stats(&g_s);
	zassert_equal(3u, st->scan_reports);
	zassert_equal(0u, st->acquired);

	/*
	 * And the sweep keeps re-arming bounded windows, because RADIANT_TIME_NEVER
	 * is not a legal window edge - there is no open-ended receive to leave
	 * running.
	 */
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(1u, g_w.set_index);
	zassert_true(g_w.t_close != RADIANT_TIME_NEVER);
	win_run();

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/*
 * radiant_search_chan_mode() is what a caller must check before converting a
 * matched channel to tracking - api_search_acquired() used to skip it and
 * called radiant_channel_on_acquired() unconditionally, silently turning a
 * background scan into a one-shot acquire. radiant_api.c has no slave-side test
 * scaffolding of its own (see the API composition suite's README), so this
 * is the coverage there is.
 */
ZTEST(radiant_search, test_chan_mode_reports_which_kind_of_search)
{
	bring_up(false);

	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_SCAN, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_MODE_ACQUIRE, radiant_search_chan_mode(&g_s, 0u));
	zassert_equal(RADIANT_SEARCH_MODE_SCAN, radiant_search_chan_mode(&g_s, 1u));
	/* Not searching at all: the safe default is the mode that does not
	 * keep searching, so a caller that got this wrong fails toward ending
	 * a search rather than toward leaving one running forever. */
	zassert_equal(RADIANT_SEARCH_MODE_ACQUIRE, radiant_search_chan_mode(&g_s, 2u));

	zassert_ok(radiant_search_end(&g_s, 0u));
	zassert_ok(radiant_search_end(&g_s, 1u));
	end_of_test();
}

/* ---------------------------------------------------------------------------
 * 6. A truncated window does not skip a set
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_search, test_truncated_windows_do_not_skip_a_set)
{
	const struct radiant_search_stats *st;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	/* Four quarter-length windows: the scheduler kept taking the radio back
	 * for a tracked channel. The set must stay selected until the dwell is
	 * actually spent on it. */
	for (uint32_t i = 0; i < 4u; i++) {
		zassert_equal(RADIANT_SEARCH_OK,
			      win_open_truncated(RADIANT_SEARCH_DWELL_DEFAULT_US / 4u));
		zassert_equal(0u, g_w.set_index, "window %u", i);
		win_run();
	}

	st = radiant_search_get_stats(&g_s);
	zassert_equal(1u, st->sets_advanced);

	/* The dwell is now fully credited, so the fifth window moves on. */
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(1u, g_w.set_index);
	win_run();

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/*
 * A SET WITH ONLY A SLIVER OF DWELL LEFT IS FINISHED, AND SAYS SO IN BOTH
 * ANSWERS AT ONCE. The caller's contract needs radiant_search_set_complete() and
 * radiant_search_dwell_remaining() to agree - "not finished" plus "600 us" is a
 * sweep pinned forever on chunks too short to hear anything, since an
 * arbitrated backend is likely to refuse a chunk that short, which credits
 * ZERO and never shrinks the residue.
 *
 * MEASURED: on the nRF54L15 DK beside a 1 s BLE advertiser, chunks collapsed
 * from 94200 us to 3378 us and stayed there for 11339 consecutive chunks,
 * sets_advanced stuck at 1, frames_ok at 0, while MPSL granted 97.7% of every
 * request. Same image with the advertiser off found the sensor in two chunks.
 *
 * Asserted on both functions deliberately: either alone can pass while the
 * pair is still inconsistent, and the inconsistency is what wedges the sweep.
 */
ZTEST(radiant_search, test_a_sliver_of_remaining_dwell_finishes_the_set)
{
	uint32_t owed;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	/* Spend all but a sliver - less than the epsilon - of the set's budget. */
	zassert_equal(RADIANT_SEARCH_OK,
		      win_open_truncated(RADIANT_SEARCH_DWELL_DEFAULT_US -
					 (RADIANT_SEARCH_DWELL_EPSILON_US / 2u)));
	win_run();

	owed = radiant_search_dwell_remaining(&g_s);
	zassert_equal(0u, owed, "residue %u us", owed);
	zassert_true(radiant_search_set_complete(&g_s));

	/* And the proof that it is not merely cosmetic: the sweep moves on, and
	 * the fresh set restores a full-length chunk ceiling. */
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(1u, g_w.set_index);
	zassert_equal(RADIANT_SEARCH_DWELL_DEFAULT_US, radiant_search_dwell_remaining(&g_s));
	win_run();

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* An aborted window credits nothing, which costs a dwell and cannot lose
 * coverage. Crediting it would. */
ZTEST(radiant_search, test_aborted_window_credits_nothing)
{
	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(0u, g_w.set_index);
	zassert_ok(radiant_radio_abort());

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(0u, g_w.set_index);
	win_run();

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* The scheduler asked, then could not arm. Same rule. */
ZTEST(radiant_search, test_arm_failure_leaves_the_set_selected)
{
	struct radiant_search_window w;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_ok(radiant_search_window(&g_s, radiant_radio_now() + 1000u, &w));
	zassert_equal(0u, w.set_index);
	radiant_search_arm_failed(&g_s);

	zassert_ok(radiant_search_window(&g_s, radiant_radio_now() + 1000u, &w));
	zassert_equal(0u, w.set_index);

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* Only one window may be in flight; the HAL has one operation slot. */
ZTEST(radiant_search, test_second_window_while_one_is_armed_is_refused)
{
	struct radiant_search_window w;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(RADIANT_SEARCH_ESTATE,
		      radiant_search_window(&g_s, radiant_radio_now() + 1000u, &w));
	win_run();

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* ---------------------------------------------------------------------------
 * Timeouts and late events
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_search, test_search_timeout_fires_and_the_channel_leaves)
{
	RADIANT_TEST_FULL_TABLE();

	bring_up(false);

	/* Two dwells' worth, so the timeout lands mid-sweep with nothing heard. */
	zassert_ok(radiant_search_begin(&g_s, 7u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), 2u * RADIANT_SEARCH_DWELL_DEFAULT_US));

	(void)pump(6u);

	zassert_equal(1u, g_cap.n_timeout);
	zassert_equal(7u, g_cap.timeout_chan[0]);
	zassert_false(radiant_search_is_searching(&g_s, 7u));
	zassert_equal(0u, radiant_search_n_searching(&g_s));
	zassert_equal(1u, radiant_search_get_stats(&g_s)->timeouts);

	/* And with nothing searching the module stops asking for the radio. */
	zassert_equal(RADIANT_SEARCH_ENOENT,
		      radiant_search_window(&g_s, radiant_radio_now() + 1000u, &g_w));

	end_of_test();
}

/* Scan mode's infinite search does not expire. */
ZTEST(radiant_search, test_scan_mode_has_no_timeout)
{
	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_SCAN, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	(void)pump(4u);
	radiant_search_tick(&g_s, radiant_radio_now() + 10u * RADIANT_SEARCH_TIMEOUT_DEFAULT_US);

	zassert_equal(0u, g_cap.n_timeout);
	zassert_true(radiant_search_is_searching(&g_s, 0u));

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/*
 * An event carrying the id of an operation that already ended. On real hardware
 * the frame was in the receiver's pipeline when abort() ran. It must be counted
 * and ignored - never acquired on, because the filter table it would be indexed
 * against belongs to a different set by now.
 */
ZTEST(radiant_search, test_late_event_never_acquires)
{
	struct fake_radio_air air;
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;
	uint32_t dead_op;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				    radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	dead_op = g_op;
	win_run();
	zassert_equal(0u, g_cap.n_acquired);

	len = fake_radio_build_ant_frame(frame, 0x0C03u, 0x0Bu, 5u, payload8);
	fake_radio_air_init(&air);
	air.t_sync = radiant_radio_now();
	memcpy(air.bytes, frame, len);
	air.len = len;
	zassert_ok(fake_radio_inject_late_rx(dead_op, &air, 3u));

	zassert_equal(0u, g_cap.n_acquired);
	zassert_equal(1u, radiant_search_get_stats(&g_s)->late_events);

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* ---------------------------------------------------------------------------
 * A search record is published whole (security review 2026-11-22, Low)
 *
 * handle_ok() reads a channel's record from the radio interrupt, while
 * radiant_search_begin() and radiant_search_end() write it from a thread. A
 * record that reads active with its filter not yet written is a full-wildcard
 * ACQUIRE, so an interrupt landing mid-begin made a pinned channel acquire
 * whatever device it heard. begin built the record in place, active first.
 *
 * The torn instant itself cannot be reached from a single-threaded suite: it
 * lies between two plain stores with no call between them, so there is no
 * point at which a test could run the interrupt. What can be tested is the
 * shape of the fix. begin and end must make their change inside
 * radiant_event_crit_enter()/exit(), and test_event.c's port hook runs a probe
 * at each edge of that section - the only two instants of a guarded update an
 * interrupt can observe. The probe plays the interrupt there: it checks the
 * record is either inactive or whole, and offers the armed window a frame from
 * a device the record must refuse. Before the fix the probe never ran.
 * ---------------------------------------------------------------------------
 */

static struct {
	uint8_t                         chan;
	/* The records the interrupt may see: the old one (a re-issue) and the
	 * new one, each whole. */
	struct radiant_search_id_filter want[2];
	uint8_t                         n_want;
	enum radiant_search_mode        mode;
	uint32_t                        n_edges;
	uint32_t                        n_active;
	uint32_t                        n_torn;
	bool                            busy;
} g_probe;

static void crit_probe(bool entering)
{
	const struct radiant_search_chan *ch = &g_s.chans[g_probe.chan];
	struct radiant_rx_event           evt;
	uint8_t                           frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t                           len;

	ARG_UNUSED(entering);
	if (g_probe.busy) {
		return;
	}
	g_probe.busy = true;
	g_probe.n_edges++;
	if (ch->active) {
		bool whole = false;

		g_probe.n_active++;
		for (uint8_t i = 0u; i < g_probe.n_want; i++) {
			if (ch->mode == g_probe.mode &&
			    ch->want.device_number == g_probe.want[i].device_number &&
			    ch->want.device_type == g_probe.want[i].device_type &&
			    ch->want.trans_type == g_probe.want[i].trans_type) {
				whole = true;
			}
		}
		if (!whole) {
			g_probe.n_torn++;
		}
	}

	/* A heart-rate strap (type 0x78) on filter 0 of the armed window: the
	 * record wants a power meter (0x0B), and channel 0's search wants a
	 * type nothing on the air has, so nobody may take it. */
	len = fake_radio_build_ant_frame(frame, 0x0500u, 0x78u, 1u, payload8);
	memset(&evt, 0, sizeof(evt));
	evt.op = g_op;
	evt.status = RADIANT_RADIO_STATUS_OK;
	evt.t_sync = g_w.t_open + 1000u;
	evt.t_sync_exact = true;
	evt.filter_index = 0u;
	evt.body = &frame[RADIANT_FRAME_ADDR_LEN_SEARCH];
	evt.body_len = (uint8_t)(len - RADIANT_FRAME_ADDR_LEN_SEARCH);
	radiant_search_on_rx(&g_s, &evt);
	g_probe.busy = false;
}

static void probe_arm(uint8_t chan, const struct radiant_search_id_filter *want,
		      enum radiant_search_mode mode)
{
	/* Channel 0 keeps a window armed and is offered every probe frame; it
	 * wants device type 0x01, which no probe frame carries. */
	static const struct radiant_search_id_filter want_none = { 0u, 0x01u, 0u };

	memset(&g_probe, 0, sizeof(g_probe));
	g_probe.chan = chan;
	g_probe.want[0] = *want;
	g_probe.n_want = 1u;
	g_probe.mode = mode;
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_none,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	radiant_test_crit_probe = crit_probe;
}

static void probe_check(const char *what)
{
	radiant_test_crit_probe = NULL;
	zassert_true(g_probe.n_edges >= 2u,
		     "%s made its change outside the critical section (%u edges): "
		     "the radio interrupt can read the record half written",
		     what, g_probe.n_edges);
	zassert_equal(0u, g_probe.n_torn,
		      "%s: the interrupt saw an active record whose filter or "
		      "mode was not the one asked for", what);
	zassert_equal(0u, g_cap.n_acquired,
		      "%s: a frame offered mid-update was acquired (channel %u)",
		      what, (unsigned int)g_cap.chan[0]);
	zassert_true(radiant_search_get_stats(&g_s)->frames_ok >= g_probe.n_edges,
		     "%s: the probe's frames never reached the offer loop", what);
}

ZTEST(radiant_search, test_begin_publishes_the_record_whole)
{
	static const struct radiant_search_id_filter want_pwr = { 0u, 0x0Bu, 0u };

	bring_up(false);
	probe_arm(1u, &want_pwr, RADIANT_SEARCH_MODE_ACQUIRE);

	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE, &want_pwr,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	probe_check("a fresh begin");
	zassert_true(radiant_search_is_searching(&g_s, 1u));
	zassert_equal(1u, g_probe.n_active,
		      "the record must be inactive just before the section and "
		      "whole just after it");

	/* Re-issuing replaces a live record: the interrupt sees the old one
	 * whole or the new one whole, never a mix. */
	{
		static const struct radiant_search_id_filter want_fe = { 0u, 0x11u, 0u };

		g_probe.want[1] = want_fe;
		g_probe.n_want = 2u;
		g_probe.n_edges = 0u;
		g_probe.n_active = 0u;
		radiant_test_crit_probe = crit_probe;
		zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE,
						&want_fe, radiant_radio_now(),
						RADIANT_SEARCH_TIMEOUT_NONE));
		probe_check("a re-issued begin");
		zassert_equal(0x11u, g_s.chans[1].want.device_type);
	}

	win_run();
	zassert_ok(radiant_search_end(&g_s, 0u));
	zassert_ok(radiant_search_end(&g_s, 1u));
	end_of_test();
}

ZTEST(radiant_search, test_end_clears_the_record_whole)
{
	static const struct radiant_search_id_filter want_pwr = { 0u, 0x0Bu, 0u };

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE, &want_pwr,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	probe_arm(1u, &want_pwr, RADIANT_SEARCH_MODE_ACQUIRE);

	zassert_ok(radiant_search_end(&g_s, 1u));
	probe_check("end");
	zassert_false(radiant_search_is_searching(&g_s, 1u));
	zassert_equal(1u, g_probe.n_active,
		      "the record must be whole just before the section and "
		      "gone just after it");

	win_run();
	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

/* ---------------------------------------------------------------------------
 * Argument handling
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_search, test_rejects_bad_arguments)
{
	struct radiant_search_cfg cfg;
	struct radiant_search_window w;

	radiant_search_cfg_default(&cfg);
	zassert_equal(RADIANT_SEARCH_EINVAL, radiant_search_init(NULL, &cfg, NULL, NULL));
	zassert_equal(RADIANT_SEARCH_EINVAL, radiant_search_init(&g_s, NULL, NULL, NULL));

	cfg.rf_index = (uint8_t)(RADIANT_RF_INDEX_MAX + 1u);
	zassert_equal(RADIANT_SEARCH_EINVAL, radiant_search_init(&g_s, &cfg, NULL, NULL));

	radiant_search_cfg_default(&cfg);
	cfg.dwell_us = 0u;
	zassert_equal(RADIANT_SEARCH_EINVAL, radiant_search_init(&g_s, &cfg, NULL, NULL));

	bring_up(false);
	zassert_equal(RADIANT_SEARCH_EINVAL,
		      radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, NULL,
				       radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(RADIANT_SEARCH_ENOSPC,
		      radiant_search_begin(&g_s, (uint8_t)RADIANT_SEARCH_MAX_CHANNELS,
				       RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
				       radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(RADIANT_SEARCH_ENOENT, radiant_search_end(&g_s, 0u));
	zassert_equal(RADIANT_SEARCH_EINVAL,
		      radiant_search_window(&g_s, radiant_radio_now(), NULL));
	zassert_equal(RADIANT_SEARCH_ENOENT,
		      radiant_search_window(&g_s, radiant_radio_now() + 1000u, &w));

	/* Nothing armed, so nothing owns any operation. */
	zassert_false(radiant_search_owns_op(&g_s, 0u));
	zassert_false(radiant_search_owns_op(&g_s, 1u));

	end_of_test();
}

/* Every channel slot the project is sized for must actually be usable, because
 * a 32-channel dongle is the capability and an off-by-one here would cap it at
 * 31 silently. */
#if defined(CONFIG_RADIANT_SEARCH_COVERAGE)
/* ADR 0018's per-set phase coverage. RADIANT_SEARCH_COVERAGE_PERIOD_US folds
 * the phase, so an origin that is a multiple of it puts phases where the
 * arithmetic below can name them. */
#define COV_P    RADIANT_SEARCH_COVERAGE_PERIOD_US
#define COV_FULL UINT32_MAX
#define COV_T0   ((radiant_time_t)(COV_P * 8u))

static void coverage_begin(void)
{
	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
}

/* A chunk that opened and ran to close at the phases given. The window call is
 * the pump's; only the chunk's actual bounds matter to coverage. */
static void coverage_chunk(radiant_time_t open, uint32_t len_us)
{
	struct radiant_search_window w;

	zassert_ok(radiant_search_window(&g_s, open, &w));
	radiant_search_armed(&g_s, RADIANT_SEARCH_OP_EXTERNAL, open,
			     open + (radiant_time_t)len_us);
	radiant_search_on_done(&g_s, true, true, open + (radiant_time_t)len_us);
}

static uint32_t coverage_uncovered(void)
{
	return radiant_search_get_stats(&g_s)->sets_advanced_uncovered;
}

/* The next set is selected by the next window, which is what closes this one
 * and counts it. Not ran to completion here: only the counter is asserted. */
static void coverage_advance(void)
{
	struct radiant_search_window w;

	zassert_ok(radiant_search_window(&g_s, COV_T0 + 40u * COV_P, &w));
}

ZTEST(radiant_search, test_coverage_a_whole_dwell_leaves_nothing_uncovered)
{
	coverage_begin();

	coverage_chunk(COV_T0, RADIANT_SEARCH_DWELL_DEFAULT_US);
	zassert_equal(COV_FULL, g_s.phase_mask);

	coverage_advance();
	zassert_equal(0u, coverage_uncovered());
	zassert_equal(2u, radiant_search_get_stats(&g_s)->sets_advanced);
	radiant_search_on_done(&g_s, false, false, 0u);
	end_of_test();
}

/*
 * THE COUNTER'S JOB. The MPSL shape from ADR 0018: phase-locked chunks that
 * together credit a full dwell, so the set advances on time, and that leave
 * the band after the tracked slot unlistened in every period. The mask has the
 * hole, the set advances anyway (credit is unchanged) and it is counted.
 */
ZTEST(radiant_search, test_coverage_phase_locked_chunks_leave_a_hole_and_are_counted)
{
	coverage_begin();

	/* The two chunks between the three bands, then the first of the next
	 * period: 265 ms of credit, a whole dwell. */
	coverage_chunk(COV_T0 + 25000u, 94000u);
	coverage_chunk(COV_T0 + 144000u, 77000u);
	coverage_chunk(COV_T0 + COV_P + 25000u, 94000u);

	zassert_true(radiant_search_set_complete(&g_s));
	zassert_equal(0u, g_s.phase_mask & (uint32_t)BIT_MASK(3));
	zassert_not_equal(COV_FULL, g_s.phase_mask);
	zassert_equal(0u, coverage_uncovered());

	coverage_advance();
	zassert_equal(1u, coverage_uncovered());
	zassert_equal(2u, radiant_search_get_stats(&g_s)->sets_advanced);
	radiant_search_on_done(&g_s, false, false, 0u);
	end_of_test();
}

/* A chunk the scheduler's A9-3 reclaimed: reported far past its own end. It
 * heard nothing, so it marks nothing (and credits nothing; see
 * test_a_reclaimed_chunk_credits_no_dwell). */
ZTEST(radiant_search, test_coverage_a_reclaimed_chunk_marks_no_phase)
{
	const uint32_t len = 50000u;
	struct radiant_search_window w;

	coverage_begin();

	zassert_ok(radiant_search_window(&g_s, COV_T0, &w));
	radiant_search_armed(&g_s, RADIANT_SEARCH_OP_EXTERNAL, COV_T0, COV_T0 + len);
	radiant_search_on_done(&g_s, false, true,
			       COV_T0 + len + RADIANT_SCHED_ARMED_STALE_US + 1u);

	zassert_equal(0u, g_s.phase_mask);
	zassert_equal(RADIANT_SEARCH_DWELL_DEFAULT_US, radiant_search_dwell_remaining(&g_s));
	end_of_test();
}

/* A chunk near the phase wrap: the bins at both ends of the period, not the
 * ones between them. */
ZTEST(radiant_search, test_coverage_a_chunk_across_the_phase_wrap_marks_both_ends)
{
	struct radiant_search_window w;
	radiant_time_t open = COV_T0 + COV_P - 5000u;

	coverage_begin();

	zassert_ok(radiant_search_window(&g_s, open, &w));
	radiant_search_armed(&g_s, RADIANT_SEARCH_OP_EXTERNAL, open, open + 10000u);
	radiant_search_on_done(&g_s, true, true, open + 10000u);

	zassert_equal((uint32_t)BIT(31) | (uint32_t)BIT(0), g_s.phase_mask,
		      "0x%08x", g_s.phase_mask);
	end_of_test();
}

/* A displaced chunk (aborted before its close) marks only what it heard. */
ZTEST(radiant_search, test_coverage_a_displaced_chunk_marks_only_what_it_heard)
{
	struct radiant_search_window w;

	coverage_begin();

	zassert_ok(radiant_search_window(&g_s, COV_T0, &w));
	radiant_search_armed(&g_s, RADIANT_SEARCH_OP_EXTERNAL, COV_T0, COV_T0 + 100000u);
	radiant_search_on_done(&g_s, false, true, COV_T0 + 8000u + 1u);

	zassert_equal(BIT_MASK(2), g_s.phase_mask, "0x%08x", g_s.phase_mask);
	end_of_test();
}
#endif /* CONFIG_RADIANT_SEARCH_COVERAGE */

/*
 * A chunk the scheduler's A9-3 reclaimed (reported more than
 * RADIANT_SCHED_ARMED_STALE_US past its close) is a chunk the backend had
 * lost: it heard nothing, so it credits no dwell. It used to clamp to t_close
 * and count as a whole listen.
 */
ZTEST(radiant_search, test_a_reclaimed_chunk_credits_no_dwell)
{
	const radiant_time_t t0 = 1000000u;
	const uint32_t len = 50000u;
	struct radiant_search_window w;

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want_any,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));

	zassert_ok(radiant_search_window(&g_s, t0, &w));
	radiant_search_armed(&g_s, RADIANT_SEARCH_OP_EXTERNAL, t0, t0 + len);
	radiant_search_on_done(&g_s, false, true,
			       t0 + len + RADIANT_SCHED_ARMED_STALE_US + 1u);

	zassert_equal(0u, g_s.set_dwell_us, "%u us", g_s.set_dwell_us);
	zassert_equal(1u, radiant_search_get_stats(&g_s)->reclaimed_chunks);
	zassert_false(radiant_search_owns_op(&g_s, RADIANT_SEARCH_OP_EXTERNAL));

	/* Control: an ordinary abort, reported at the cut, is still credited. */
	zassert_ok(radiant_search_window(&g_s, t0 + 200000u, &w));
	radiant_search_armed(&g_s, RADIANT_SEARCH_OP_EXTERNAL, t0 + 200000u,
			     t0 + 200000u + len);
	radiant_search_on_done(&g_s, false, true, t0 + 200000u + 20000u);
	zassert_equal(20000u, g_s.set_dwell_us);
	zassert_equal(1u, radiant_search_get_stats(&g_s)->reclaimed_chunks);

	/* Control: a terminal a little past the close (lag, not a reclaim) is
	 * clamped and credited as before. */
	zassert_ok(radiant_search_window(&g_s, t0 + 400000u, &w));
	radiant_search_armed(&g_s, RADIANT_SEARCH_OP_EXTERNAL, t0 + 400000u,
			     t0 + 400000u + len);
	radiant_search_on_done(&g_s, false, true,
			       t0 + 400000u + len + RADIANT_SCHED_ARMED_STALE_US);
	zassert_equal(20000u + len, g_s.set_dwell_us);
	zassert_equal(1u, radiant_search_get_stats(&g_s)->reclaimed_chunks);
	end_of_test();
}

ZTEST(radiant_search, test_all_channel_slots_can_search)
{
	bring_up(false);

	for (uint8_t c = 0; c < (uint8_t)RADIANT_SEARCH_MAX_CHANNELS; c++) {
		zassert_ok(radiant_search_begin(&g_s, c, RADIANT_SEARCH_MODE_ACQUIRE,
					    &want_any, radiant_radio_now(),
					    RADIANT_SEARCH_TIMEOUT_NONE));
	}
	zassert_equal((uint8_t)RADIANT_SEARCH_MAX_CHANNELS, radiant_search_n_searching(&g_s));

	/* And they are all served by ONE window, which is the whole point. */
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(1u, fake_radio_stats()->arms_rx);
	win_run();

	for (uint8_t c = 0; c < (uint8_t)RADIANT_SEARCH_MAX_CHANNELS; c++) {
		zassert_ok(radiant_search_end(&g_s, c));
	}
	end_of_test();
}

/* ---------------------------------------------------------------------------
 * Proximity search (0x71): radiant_search_id_filter.min_rssi_dbm
 *
 * The fake radio hears every frame at FAKE_RADIO_RSSI_BENCH_DBM (-17), so a
 * threshold of -10 makes it "too far" and one of -30 "near enough".
 * ---------------------------------------------------------------------------
 */

#define PROX_TOO_STRONG_DBM (-10) /* above the bench level: refuses */
#define PROX_EASY_DBM       (-30) /* below it: passes */

/* Device 0x0402 sits in set 0, the first window of a fresh sweep. */
static void prox_air_in_window(void)
{
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len = fake_radio_build_ant_frame(frame, 0x0402u, 0x0Bu, 5u, payload8);

	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(0u, g_w.set_index);
	zassert_ok(fake_radio_air_frame(g_w.t_open + 1000u, frame, len));
	win_run();
}

ZTEST(radiant_search, test_prox_a_weak_frame_is_refused_and_a_strong_one_claims)
{
	struct radiant_search_id_filter want = { 0u, 0x0Bu, 0u, PROX_TOO_STRONG_DBM };

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	prox_air_in_window();

	zassert_equal(0u, g_cap.n_acquired, "acquired a device below its threshold");
	zassert_equal(1u, radiant_search_get_stats(&g_s)->prox_rejected);
	zassert_true(radiant_search_is_searching(&g_s, 0u));
	/* Seen is presence, not permission: the cache still learned it. */
	zassert_equal(1u, radiant_search_seen_count(&g_s, radiant_radio_now()));

	/* The host lowers the threshold; the re-begin replaces it, steers to the
	 * cached device's set, and the same transmitter now acquires. */
	want.min_rssi_dbm = PROX_EASY_DBM;
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	prox_air_in_window();

	zassert_equal(1u, g_cap.n_acquired);
	zassert_equal(0x0402u, g_cap.res[0].id.device_number);
	zassert_equal(1u, radiant_search_get_stats(&g_s)->prox_rejected);
	end_of_test();
}

ZTEST(radiant_search, test_prox_a_frame_with_no_rssi_is_refused)
{
	struct radiant_search_id_filter want = { 0u, 0x0Bu, 0u, PROX_EASY_DBM };

	/* A radio that reports no RSSI: under a threshold, fail closed. */
	fake_radio_caps_mut()->has_rssi = false;
	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	prox_air_in_window();

	zassert_equal(0u, g_cap.n_acquired);
	zassert_equal(1u, radiant_search_get_stats(&g_s)->prox_rejected);

	/* And with the threshold off the same radio acquires as before. */
	want.min_rssi_dbm = 0;
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	prox_air_in_window();
	zassert_equal(1u, g_cap.n_acquired);
	end_of_test();
}

ZTEST(radiant_search, test_prox_a_refused_frame_leaves_the_claim_for_another_channel)
{
	struct radiant_search_id_filter near_only = { 0u, 0x0Bu, 0u, PROX_TOO_STRONG_DBM };
	struct radiant_search_id_filter any = { 0u, 0x0Bu, 0u, 0 };

	bring_up(false);
	/* Channel 0 comes first in the offer loop, and refuses. */
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &near_only,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_ok(radiant_search_begin(&g_s, 1u, RADIANT_SEARCH_MODE_ACQUIRE, &any,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	prox_air_in_window();

	zassert_equal(1u, g_cap.n_acquired);
	zassert_equal(1u, g_cap.chan[0], "the refused frame spent the frame's claim");
	zassert_equal(1u, radiant_search_get_stats(&g_s)->prox_rejected);
	zassert_true(radiant_search_is_searching(&g_s, 0u));

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

ZTEST(radiant_search, test_prox_a_scan_channel_ignores_the_threshold)
{
	struct radiant_search_id_filter want = { 0u, 0x0Bu, 0u, PROX_TOO_STRONG_DBM };

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_SCAN, &want,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	prox_air_in_window();

	/* ANT: proximity search does not apply to continuous scanning. */
	zassert_equal(1u, g_cap.n_acquired);
	zassert_equal(1u, radiant_search_get_stats(&g_s)->scan_reports);
	zassert_equal(0u, radiant_search_get_stats(&g_s)->prox_rejected);

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}

ZTEST(radiant_search, test_prox_threshold_zero_behaves_as_before)
{
	struct radiant_search_id_filter want = { 0u, 0x0Bu, 0u, 0 };

	bring_up(false);
	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	prox_air_in_window();

	zassert_equal(1u, g_cap.n_acquired);
	zassert_equal(0u, radiant_search_get_stats(&g_s)->prox_rejected);
	end_of_test();
}

/* The seen cache steers a thresholded search to a device it has heard, but
 * steering is not acquiring: the claim still needs a live frame that passes. */
ZTEST(radiant_search, test_prox_a_cache_steered_search_still_needs_a_passing_frame)
{
	struct radiant_search_id_filter want = { 0u, 0x0Bu, 0u, PROX_TOO_STRONG_DBM };
	struct radiant_channel_id id = { 0x09A1u, 0x0Bu, 5u };
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;
	uint16_t target;

	bring_up(false);
	target = radiant_search_set_for_devnum(&g_s, id.device_number);
	radiant_search_seen_note(&g_s, &id, radiant_radio_now());

	zassert_ok(radiant_search_begin(&g_s, 0u, RADIANT_SEARCH_MODE_ACQUIRE, &want,
					radiant_radio_now(), RADIANT_SEARCH_TIMEOUT_NONE));
	zassert_equal(RADIANT_SEARCH_OK, win_open());
	zassert_equal(target, g_w.set_index);
	zassert_true(g_w.from_cache);

	len = fake_radio_build_ant_frame(frame, id.device_number, id.device_type,
					 id.trans_type, payload8);
	zassert_ok(fake_radio_air_frame(g_w.t_open + 1000u, frame, len));
	win_run();

	zassert_equal(0u, g_cap.n_acquired, "a cache steer acquired a too-weak device");
	zassert_equal(0u, radiant_search_get_stats(&g_s)->cache_acquires);
	zassert_equal(1u, radiant_search_get_stats(&g_s)->prox_rejected);
	zassert_true(radiant_search_is_searching(&g_s, 0u));

	zassert_ok(radiant_search_end(&g_s, 0u));
	end_of_test();
}
