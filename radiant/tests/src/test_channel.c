/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original clean-room work. Written against
 * radiant/include/radiant/radiant_channel.h, radiant/include/radiant/radiant_radio_hal.h,
 * radiant/tests/fake_radio.h, docs/sdk-ant-contract.md and the measurements
 * in docs/ant-radio-link.md. Nothing here derives from sdk-ant, from libant.a,
 * or from any ANT+ device profile document.
 *
 * The channel state machine calls no HAL function, so most of this suite is
 * pure-function assertion: a transition table, and the exact wire byte every
 * refusal produces. The mock is linked in for three cases that are not: a
 * master's first transmit (proved by arming it against the mock and reading
 * back t_sync, not just asserting the arithmetic), a close racing an
 * operation in flight (an ordinary outcome, not an edge case - the HAL
 * guarantees the cancelled op's terminal event still arrives), and a late
 * event for an op id nobody owns any more (the mock never produces one
 * unprompted).
 *
 * Every test ends idle with zero violations (fake_radio_is_idle() /
 * fake_radio_viol_count()). The rx/tx callbacks forward terminal events into
 * radiant_channel_on_terminal(), exactly as radiant_sched.c will, and run in
 * the mock's callback context - so this also checks the state machine is
 * ISR-callable: no lock, no allocation, no unbounded work.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_channel.h>
#include <radiant/radiant_event.h>
#include <radiant/radiant_frame.h>
#include "../fake_radio.h"
#include "../full_table.h"

/* Pinned by literal (review 2026-10-31, E1-6): every test below derives its
 * expectation from the same macro it checks, so without these an edit moves
 * both. RX_FAIL_TO_SEARCH is host-visible (EVENT_RX_FAIL_GO_TO_SEARCH);
 * radiant_channel.c's _Static_assert only catches it moving UP. */
BUILD_ASSERT(RADIANT_CHANNEL_RX_FAIL_TO_SEARCH == 8u,
	     "host-visible miss budget moved");
BUILD_ASSERT(RADIANT_CHANNEL_GUARD_MIN_US == 100u, "guard floor moved");
BUILD_ASSERT(RADIANT_CHANNEL_GUARD_MAX_US == 400u, "guard ceiling moved");
BUILD_ASSERT(RADIANT_CHANNEL_GUARD_K == 4u, "guard multiplier moved");
BUILD_ASSERT(RADIANT_CHANNEL_GUARD_LOCK_SLOTS == 8u, "guard lock moved");
BUILD_ASSERT(RADIANT_CHANNEL_DRIFT_WORST_US == 25u, "drift budget moved");

/* ---------------------------------------------------------------------------
 * Fixtures
 * ---------------------------------------------------------------------------
 */

/* The Spike A sensor, so the numbers in this file match the ones in
 * docs/evidence/spike-a-results.md and in the other suites: #14871, device type 0x0B
 * (power), transmission type 5. */
#define TEST_DEVNUM    0x3A17u
#define TEST_DEVTYPE   0x0Bu
#define TEST_TRANSTYPE 5u

/* Channel types, spelled here rather than pulled from radiant/include/radiant/radiant_wire.h: this
 * application does not include the serial layer's generated header, and
 * radiant_channel.h asserts the master bit against it wherever it is in scope. */
#define TYPE_SLAVE          0x00u
#define TYPE_MASTER         0x10u
#define TYPE_SHARED_SLAVE   0x20u
#define TYPE_SHARED_MASTER  0x30u
#define TYPE_SLAVE_RX_ONLY  0x40u
#define TYPE_MASTER_TX_ONLY 0x50u

/*
 * The ANT+ period in microseconds, computed the way radiant_channel.c computes it.
 * Spelled as a literal as well as asserted against the conversion, because a
 * test that derives its expectation from the code under test proves only that
 * the code is self-consistent.
 */
#define RADIANT_ANT_PLUS_PERIOD_US 249695u

/* ── The event sink ─────────────────────────────────────────────────────────
 *
 * radiant_channel_event_out() is declared by radiant_channel.h and implemented by
 * radiant_event.c in the firmware. Here it is a recorder. The inversion is the
 * same one <radiant/radiant_ant.h> uses for radiant_ant_on_message(): resolved at link time,
 * exactly one definition per image.
 */
struct evt_rec {
	uint8_t channel;
	uint8_t code;
};

#define EVT_MAX 64
static struct evt_rec evts[EVT_MAX];
static uint32_t n_evts;

void radiant_channel_event_out(uint8_t channel, uint8_t event_code)
{
	if (n_evts < EVT_MAX) {
		evts[n_evts].channel = channel;
		evts[n_evts].code = event_code;
	}
	n_evts++;
}

static uint32_t evt_count_of(uint8_t channel, uint8_t code)
{
	uint32_t n = 0u;
	uint32_t i;

	for (i = 0u; i < n_evts && i < EVT_MAX; i++) {
		if (evts[i].channel == channel && evts[i].code == code) {
			n++;
		}
	}

	return n;
}

/* ── The scheduler stand-in ─────────────────────────────────────────────────
 *
 * What radiant_sched.c will do with a terminal event, reduced to its one
 * obligation: hand it to the channel layer and let the op id decide whether it
 * belongs to anybody.
 */
static uint32_t n_terminal;      /* terminal events seen */
static uint32_t n_terminal_stale; /* ... that no channel owned */

static void feed_terminal(uint32_t op, enum radiant_radio_status status)
{
	n_terminal++;
	if (radiant_channel_on_terminal(op, status, radiant_radio_now()) < 0) {
		n_terminal_stale++;
	}
}

static void rx_cb(const struct radiant_rx_event *e, void *user)
{
	ARG_UNUSED(user);

	if (e->status == RADIANT_RADIO_STATUS_TIMEOUT ||
	    e->status == RADIANT_RADIO_STATUS_ABORTED ||
	    e->status == RADIANT_RADIO_STATUS_FAILED) {
		feed_terminal(e->op, e->status);
	}
}

static void tx_cb(const struct radiant_tx_event *e, void *user)
{
	ARG_UNUSED(user);
	/* Every transmit event is terminal. */
	feed_terminal(e->op, e->status);
}

static const struct radiant_radio_cbs cbs = { rx_cb, tx_cb };

/*
 * A tracking-geometry filter for the test sensor. FILE SCOPE ON PURPOSE:
 * radiant_rx_req.filters is core-owned and must stay valid until the terminal
 * event, so a stack local in a helper would be a dangling pointer the instant
 * the helper returned - and the mock would happily read it.
 */
static struct radiant_rx_filter track_filter;

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	fake_radio_reset();
	radiant_channel_init();

	memset(evts, 0, sizeof(evts));
	n_evts = 0u;
	n_terminal = 0u;
	n_terminal_stale = 0u;

	memset(&track_filter, 0, sizeof(track_filter));
	track_filter.addr[0] = RADIANT_NET_ADDR_ANT_PLUS_0;
	track_filter.addr[1] = RADIANT_NET_ADDR_ANT_PLUS_1;
	track_filter.addr[2] = (uint8_t)(TEST_DEVNUM & 0xFFu);
	track_filter.addr[3] = (uint8_t)(TEST_DEVNUM >> 8);
	track_filter.addr[4] = TEST_DEVTYPE;
	track_filter.addr_len = RADIANT_FRAME_ADDR_LEN_TRACKING;
}

static void up(void)
{
	zassert_equal(RADIANT_RADIO_OK_RC, radiant_radio_init(&cbs, NULL));
	zassert_equal(RADIANT_RADIO_OK_RC, radiant_radio_enable());
}

/* The two end-of-test habits fake_radio.h asks for, in one call so no test can
 * forget half of them. */
static void radio_clean(void)
{
	zassert_true(fake_radio_is_idle(), "%s", fake_radio_busy_reason());
	zassert_equal(0u, fake_radio_viol_count(), "%s",
		      fake_radio_viol_name(fake_radio_viol(0)->code));
}

/* Assign + set an ID, the minimum a channel needs before it may be opened. */
static void assign_and_id(uint8_t ch, uint8_t type)
{
	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(ch, type, 0u, 0u), "assign(%u)", ch);
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_id_set(ch, TEST_DEVNUM, TEST_DEVTYPE,
					 TEST_TRANSTYPE),
		      "id_set(%u)", ch);
}

/* Arm a receive window the way radiant_sched.c would, and bind it to the channel.
 * Returns the op id. */
static uint32_t arm_rx_for(uint8_t ch, radiant_time_t t_open, radiant_time_t t_close)
{
	struct radiant_rx_req req;
	uint32_t op = 0u;

	memset(&req, 0, sizeof(req));
	req.fmt = radiant_frame_format(RADIANT_FRAME_CFG_TRACKING);
	req.rf_index = RADIANT_RF_INDEX_ANT_PLUS;
	req.filters = &track_filter;
	req.n_filters = 1u;
	req.t_open = t_open;
	req.t_close = t_close;

	zassert_equal(RADIANT_RADIO_OK_RC, radiant_radio_rx(&req, &op));
	zassert_not_equal(0u, op);

	radiant_channel_bind_op(ch, op);
	return op;
}

ZTEST_SUITE(radiant_channel, NULL, NULL, before, NULL, NULL);

/* ---------------------------------------------------------------------------
 * Sizing and units
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_channel, test_event_queue_depth_follows_the_count)
{
	/* 64 above 16 channels, 32 at 16 or fewer: the smallest power of two
	 * that leaves one data slot per channel above the terminal reserve. */
	if (RADIANT_CHANNEL_COUNT <= 16u) {
		zassert_equal(32u, RADIANT_EVENT_QUEUE_DEPTH);
	} else {
		zassert_equal(64u, RADIANT_EVENT_QUEUE_DEPTH);
	}
	zassert_true(RADIANT_EVENT_QUEUE_DEPTH >=
		     RADIANT_CHANNEL_COUNT + RADIANT_EVENT_TERMINAL_RESERVE);
}

ZTEST(radiant_channel, test_thirty_two_channels_and_nothing_beyond)
{
	uint8_t status = 0xFFu;
	uint8_t i;

	/* The count is what Kconfig asked for, and the default is the serial
	 * protocol's 32 (radiant.unit.ch4 sizes it down). */
	zassert_equal((uint32_t)CONFIG_RADIANT_MAX_CHANNELS, RADIANT_CHANNEL_COUNT);
#if CONFIG_RADIANT_MAX_CHANNELS == 32
	zassert_equal(32u, RADIANT_CHANNEL_COUNT);
#endif

	for (i = 0u; i < RADIANT_CHANNEL_COUNT; i++) {
		zassert_equal(RADIANT_CH_STATE_UNASSIGNED,
			      radiant_channel_state_get(i),
			      "channel %u", i);
		zassert_equal(RADIANT_CH_OK, radiant_channel_status_get(i, &status),
			      "status_get(%u)", i);
		zassert_equal(0x00u, status, "channel %u: 0x%02x", i, status);
	}

	/* One past the end, and the top of the byte. Both are a bad channel
	 * NUMBER, which is INVALID_MESSAGE and never INVALID_PARAM. */
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE,
		      radiant_channel_status_get(RADIANT_CHANNEL_COUNT, &status));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_status_get(255u, &status));

	radio_clean();
}

ZTEST(radiant_channel, test_period_conversion_is_the_measured_one)
{
	/*
	 * 8182 counts, not 8192. <radiant/radiant_ant.h> calls 8192 "the 4 Hz that
	 * most ANT+ profiles use"; the bench measured 249,696.4 us over 744
	 * intervals, which is 8182 counts, and 8192 would be 250,000. The
	 * difference is 305 us per slot - enough to walk a receive window off
	 * a master inside a minute.
	 */
	zassert_equal(RADIANT_ANT_PLUS_PERIOD_US,
		      radiant_channel_counts_to_us(RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal(250000u, radiant_channel_counts_to_us(8192u));
	zassert_equal(1000000u, radiant_channel_counts_to_us(32768u));
	zassert_equal(2500000u, radiant_channel_search_ticks_to_us(1u));
	zassert_equal(25000000u,
		      radiant_channel_search_ticks_to_us(
			      RADIANT_CHANNEL_SEARCH_TIMEOUT_DEFAULT));

	radio_clean();
}

/* ---------------------------------------------------------------------------
 * Legal transitions
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_channel, test_full_lifecycle_master)
{
	radiant_time_t t0;
	uint8_t status = 0u;

	up();
	t0 = radiant_radio_now();

	/* UNASSIGNED -> ASSIGNED */
	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(0u, TYPE_MASTER, 0u, 0u));
	zassert_equal(RADIANT_CH_STATE_ASSIGNED, radiant_channel_state_get(0u));
	zassert_true(radiant_channel_is_master(0u));
	zassert_false(radiant_channel_is_open(0u));

	/* Configuration is legal here and only here. */
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_id_set(0u, TEST_DEVNUM, TEST_DEVTYPE,
					 TEST_TRANSTYPE));
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_period_set(0u, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal(RADIANT_CH_OK, radiant_channel_rf_freq_set(0u, RADIANT_RF_INDEX_ANT_PLUS));
	zassert_equal(RADIANT_CH_OK, radiant_channel_crc_mode_set(0u, RADIANT_CH_CRC_MODE_DEFAULT));

	zassert_equal(RADIANT_CH_OK, radiant_channel_status_get(0u, &status));
	zassert_equal((uint8_t)(TYPE_MASTER | RADIANT_CH_STATUS_ASSIGNED), status,
		      "status 0x%02x", status);

	/* ASSIGNED -> TRACKING. A master never searches. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(0u, 0u, t0));
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(0u));
	zassert_true(radiant_channel_is_open(0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_status_get(0u, &status));
	zassert_equal((uint8_t)(TYPE_MASTER | RADIANT_CH_STATUS_TRACKING), status);

	/* TRACKING -> ASSIGNED. No operation is bound, so the close completes
	 * synchronously and the event is raised before close() returns. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_close(0u, t0));
	zassert_equal(RADIANT_CH_STATE_ASSIGNED, radiant_channel_state_get(0u));
	zassert_equal(1u, evt_count_of(0u, RADIANT_CH_EVENT_CHANNEL_CLOSED),
		      "got %u",
		      evt_count_of(0u, RADIANT_CH_EVENT_CHANNEL_CLOSED));

	/* ASSIGNED -> UNASSIGNED */
	zassert_equal(RADIANT_CH_OK, radiant_channel_unassign(0u));
	zassert_equal(RADIANT_CH_STATE_UNASSIGNED, radiant_channel_state_get(0u));
	zassert_false(radiant_channel_is_master(0u));

	radio_clean();
}

ZTEST(radiant_channel, test_full_lifecycle_slave_searches_then_tracks)
{
	struct radiant_channel_id acquired;
	struct radiant_channel_id id;
	radiant_time_t t0;
	uint8_t status = 0u;

	up();
	t0 = radiant_radio_now();

	/* A wildcard slave: every field zero is "match anything". */
	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(3u, TYPE_SLAVE, 0u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_id_set(3u, 0u, 0u, 0u));
	zassert_false(radiant_channel_is_master(3u));

	/* ASSIGNED -> SEARCHING, with the first window now rather than one
	 * period out: a searching slave has nothing to align to yet. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(3u, 0u, t0));
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(3u));
	zassert_equal(t0, radiant_channel_next_slot(3u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_status_get(3u, &status));
	zassert_equal((uint8_t)(TYPE_SLAVE | RADIANT_CH_STATUS_SEARCHING), status);

	/* The configured ID is still the wildcard while searching. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_id_get(3u, &id));
	zassert_equal(0u, id.device_number);

	/* SEARCHING -> TRACKING, resolving the wildcards. This is how a host
	 * learns which sensor it found. */
	acquired.device_number = TEST_DEVNUM;
	acquired.device_type = TEST_DEVTYPE;
	acquired.trans_type = TEST_TRANSTYPE;
	radiant_channel_on_acquired(3u, &acquired, t0 + 1234u);

	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(3u));
	zassert_equal(RADIANT_TIME_NEVER, radiant_channel_search_deadline(3u));
	zassert_equal(t0 + 1234u + RADIANT_ANT_PLUS_PERIOD_US, radiant_channel_next_slot(3u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_id_get(3u, &id));
	zassert_equal(TEST_DEVNUM, id.device_number);
	zassert_equal(TEST_DEVTYPE, id.device_type);
	zassert_equal(TEST_TRANSTYPE, id.trans_type);

	/* Closing discards the acquired ID: a reopened wildcard channel must
	 * search again rather than silently narrow to last session's sensor. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_close(3u, t0));
	zassert_equal(RADIANT_CH_OK, radiant_channel_id_get(3u, &id));
	zassert_equal(0u, id.device_number);

	radio_clean();
}

ZTEST(radiant_channel, test_tracking_returns_to_search_after_missed_slots)
{
	struct radiant_channel_id acquired = { TEST_DEVNUM, TEST_DEVTYPE,
					   TEST_TRANSTYPE };
	radiant_time_t t0;
	radiant_time_t expected;
	uint8_t i;

	up();
	t0 = radiant_radio_now();

	assign_and_id(1u, TYPE_SLAVE);
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(1u, 0u, t0));
	radiant_channel_on_acquired(1u, &acquired, t0);

	expected = t0 + RADIANT_ANT_PLUS_PERIOD_US;
	zassert_equal(expected, radiant_channel_next_slot(1u));

	/* One short of the threshold: still tracking, and the phase has
	 * advanced by exactly one period per miss rather than drifting with
	 * the time the miss was noticed. */
	for (i = 0u; i < RADIANT_CHANNEL_RX_FAIL_TO_SEARCH - 1u; i++) {
		zassert_false(radiant_channel_on_slot_missed(1u, t0 + 999999u),
			      "%u misses", i + 1u);
		expected += RADIANT_ANT_PLUS_PERIOD_US;
		zassert_equal(expected, radiant_channel_next_slot(1u), "miss %u", i + 1u);
	}
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u));

	/* The last one. */
	zassert_true(radiant_channel_on_slot_missed(1u, t0 + 999999u));
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(1u));
	zassert_equal(1u, evt_count_of(1u, RADIANT_CH_EVENT_RX_FAIL_GO_TO_SEARCH));

	/* A frame heard again re-anchors and clears the counter. */
	radiant_channel_on_acquired(1u, &acquired, t0 + 5000000u);
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u));
	zassert_equal(t0 + 5000000u + RADIANT_ANT_PLUS_PERIOD_US, radiant_channel_next_slot(1u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	radio_clean();
}

ZTEST(radiant_channel, test_thirty_two_channels_are_independent)
{
	radiant_time_t t0;
	uint8_t i;

	RADIANT_TEST_FULL_TABLE();

	up();
	t0 = radiant_radio_now();

	/* Alternate master and slave, give each its own device number and its
	 * own period, and open them all. */
	for (i = 0u; i < RADIANT_CHANNEL_COUNT; i++) {
		uint8_t type = ((i & 1u) != 0u) ? TYPE_MASTER : TYPE_SLAVE;

		zassert_equal(RADIANT_CH_OK, radiant_channel_assign(i, type, 0u, 0u),
			      "assign(%u)", i);
		zassert_equal(RADIANT_CH_OK,
			      radiant_channel_id_set(i, (uint16_t)(1000u + i),
						 TEST_DEVTYPE, TEST_TRANSTYPE),
			      "id_set(%u)", i);
		zassert_equal(RADIANT_CH_OK,
			      radiant_channel_period_set(
				      i, (uint16_t)(RADIANT_CHANNEL_PERIOD_ANT_PLUS +
						    i)),
			      "period_set(%u)", i);
		zassert_equal(RADIANT_CH_OK,
			      radiant_channel_open(i, 0u, t0 + (radiant_time_t)i),
			      "open(%u)", i);
	}

	for (i = 0u; i < RADIANT_CHANNEL_COUNT; i++) {
		struct radiant_channel_id id;
		uint16_t period = 0u;
		bool master = ((i & 1u) != 0u);

		zassert_equal(master ? RADIANT_CH_STATE_TRACKING
				     : RADIANT_CH_STATE_SEARCHING,
			      radiant_channel_state_get(i), "state(%u)", i);
		zassert_equal(master, radiant_channel_is_master(i), "master(%u)", i);

		zassert_equal(RADIANT_CH_OK, radiant_channel_id_get(i, &id));
		zassert_equal((uint16_t)(1000u + i), id.device_number, "channel %u", i);

		zassert_equal(RADIANT_CH_OK, radiant_channel_period_get(i, &period));
		zassert_equal((uint16_t)(RADIANT_CHANNEL_PERIOD_ANT_PLUS + i),
			      period, "channel %u", i);

		/* Slot clocks differ by construction: masters wait a period,
		 * slaves do not. */
		zassert_equal(master ? (t0 + (radiant_time_t)i +
					radiant_channel_counts_to_us(period))
				     : (t0 + (radiant_time_t)i),
			      radiant_channel_next_slot(i), "next_slot(%u)", i);
	}

	/* Closing one leaves the other 31 alone. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_close(7u, t0));
	zassert_equal(RADIANT_CH_STATE_ASSIGNED, radiant_channel_state_get(7u));
	for (i = 0u; i < RADIANT_CHANNEL_COUNT; i++) {
		if (i == 7u) {
			continue;
		}
		zassert_true(radiant_channel_is_open(i), "channel %u", i);
	}

	for (i = 0u; i < RADIANT_CHANNEL_COUNT; i++) {
		if (i != 7u) {
			zassert_equal(RADIANT_CH_OK, radiant_channel_close(i, t0), "close(%u)", i);
		}
		zassert_equal(RADIANT_CH_OK, radiant_channel_unassign(i), "unassign(%u)", i);
	}

	/* Exactly one CHANNEL_CLOSED per channel and not one more: a host
	 * library that reopens on the event hangs if one is missed and reopens
	 * twice if one is duplicated. */
	zassert_equal((uint32_t)RADIANT_CHANNEL_COUNT, n_evts, "got %u", n_evts);
	for (i = 0u; i < RADIANT_CHANNEL_COUNT; i++) {
		zassert_equal(1u,
			      evt_count_of(i, RADIANT_CH_EVENT_CHANNEL_CLOSED),
			      "channel %u", i);
	}

	radio_clean();
}

/* ---------------------------------------------------------------------------
 * Illegal transitions, and the exact byte each one puts on the wire
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_channel, test_illegal_lifecycle_transitions)
{
	radiant_time_t t0;

	up();
	t0 = radiant_radio_now();

	/* Nothing works on an unassigned channel except a query. */
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_unassign(0u));
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_open(0u, 0u, t0));
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_close(0u, t0));
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_id_set(0u, 1u, 1u, 1u));
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_tx_power_set(0u, 3u, 0u));
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_search_timeout_set(0u, 4u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(0u, TYPE_MASTER, 0u, 0u));

	/* Assigning twice is WRONG_STATE, not a silent reconfiguration. */
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_assign(0u, TYPE_SLAVE, 0u, 0u));
	zassert_true(radiant_channel_is_master(0u));

	/* Open before the ID is set is its own code, and it is not
	 * WRONG_STATE: the channel is in the right state, it is missing a
	 * setting, and a host distinguishes the two. */
	zassert_equal(RADIANT_CH_ERR_ID_NOT_SET, radiant_channel_open(0u, 0u, t0));

	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_id_set(0u, TEST_DEVNUM, TEST_DEVTYPE,
					 TEST_TRANSTYPE));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(0u, 0u, t0));

	/* Open twice. */
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_open(0u, 0u, t0));

	/* Unassigning an open channel is refused rather than obliged: closing
	 * it here would swallow the CHANNEL_CLOSED the host is waiting on. */
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_unassign(0u));
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(0u));
	zassert_equal(0u, evt_count_of(0u, RADIANT_CH_EVENT_CHANNEL_CLOSED));

	/* Everything that retunes the radio is refused while open. */
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_id_set(0u, 1u, 1u, 1u));
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_period_set(0u, 4096u));
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_rf_freq_set(0u, 57u));
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_crc_mode_set(0u, 0u));
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE,
		      radiant_channel_freq_hop_table_set(0u, 1u, 2u, 3u));

	/* What does NOT retune the radio stays legal while open. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_tx_power_set(0u, 4u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_search_timeout_set(0u, 12u));

	/* Close, then close again. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_close(0u, t0));
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_close(0u, t0));
	zassert_equal(1u, evt_count_of(0u, RADIANT_CH_EVENT_CHANNEL_CLOSED));

	radio_clean();
}

ZTEST(radiant_channel, test_out_of_range_channel_is_invalid_message)
{
	const uint8_t bad = RADIANT_CHANNEL_COUNT;
	struct radiant_channel_id id;
	uint8_t table[3];
	uint16_t u16 = 0u;
	uint8_t u8 = 0u;
	uint8_t u8b = 0u;

	/*
	 * A bad channel NUMBER is INVALID_MESSAGE and a bad parameter VALUE is
	 * INVALID_PARAMETER_PROVIDED. docs/sdk-ant-contract.md calls the
	 * distinction load-bearing and host-observable, and
	 * tools/ant_conformance.py byte-diffs it, so it is checked on every
	 * entry point rather than sampled.
	 */
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE,
		      radiant_channel_assign(bad, TYPE_MASTER, 0u, 0u));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_unassign(bad));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_open(bad, 0u, 0u));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_close(bad, 0u));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_id_set(bad, 1u, 1u, 1u));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_id_get(bad, &id));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_period_set(bad, 8182u));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_period_get(bad, &u16));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_rf_freq_set(bad, 57u));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_rf_freq_get(bad, &u8));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_tx_power_set(bad, 3u, 0u));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_tx_power_get(bad, &u8, &u8b));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_search_timeout_set(bad, 10u));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE,
		      radiant_channel_lp_search_timeout_set(bad, 10u));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_crc_mode_set(bad, 0u));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_crc_mode_get(bad, &u8));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE,
		      radiant_channel_freq_hop_table_set(bad, 1u, 2u, 3u));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE,
		      radiant_channel_freq_hop_table_get(bad, table));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE,
		      radiant_channel_search_waveform_set(bad, 316u));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE,
		      radiant_channel_search_waveform_get(bad, &u16));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE,
		      radiant_channel_prox_search_set(bad, 1u, 0u, true));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE,
		      radiant_channel_prox_search_get(bad, &u8, &u8b));
	{
		int8_t dbm;

		zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE,
			      radiant_channel_prox_min_rssi(bad, &dbm));
	}
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_search_priority_set(bad, 1u));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_search_priority_get(bad, &u8));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_sharing_cycles_set(bad, 2u));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_sharing_cycles_get(bad, &u8));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_sdu_mask_config_set(bad, 0u));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_sdu_mask_config_get(bad, &u8));
	zassert_equal(RADIANT_CH_ERR_INVALID_MESSAGE, radiant_channel_status_get(bad, &u8));

	radio_clean();
}

ZTEST(radiant_channel, test_bad_parameter_values_and_bad_network)
{
	uint8_t i;

	RADIANT_TEST_FULL_TABLE();

	/* The network number has its own code, and it is checked AFTER the
	 * state - an already-assigned channel is WRONG_STATE whatever network
	 * the host names. */
	zassert_equal(RADIANT_CH_ERR_INVALID_NETWORK,
		      radiant_channel_assign(0u, TYPE_MASTER,
					 RADIANT_CHANNEL_NETWORK_COUNT, 0u));
	zassert_equal(RADIANT_CH_ERR_INVALID_NETWORK,
		      radiant_channel_assign(0u, TYPE_MASTER, 255u, 0u));
	zassert_equal(RADIANT_CH_STATE_UNASSIGNED, radiant_channel_state_get(0u));

	for (i = 0u; i < RADIANT_CHANNEL_NETWORK_COUNT; i++) {
		zassert_equal(RADIANT_CH_OK,
			      radiant_channel_assign(i, TYPE_MASTER, i, 0u),
			      "network %u", i);
	}

	/* Period: zero is not a period, and anything under the floor is a
	 * schedule the radio can never keep. */
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM, radiant_channel_period_set(0u, 0u));
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM,
		      radiant_channel_period_set(
			      0u, (uint16_t)(RADIANT_CHANNEL_PERIOD_MIN_COUNTS - 1u)));
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_period_set(0u, RADIANT_CHANNEL_PERIOD_MIN_COUNTS));
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_period_set(0u, RADIANT_CHANNEL_PERIOD_MAX_COUNTS));

	/* radiant_sched.c may raise the floor from caps, and may not lower it. */
	radiant_channel_period_floor_set(1000u);
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM, radiant_channel_period_set(0u, 999u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_period_set(0u, 1000u));
	radiant_channel_period_floor_set(1u);
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM,
		      radiant_channel_period_set(
			      0u, (uint16_t)(RADIANT_CHANNEL_PERIOD_MIN_COUNTS - 1u)));

	/* RF index: 0..124 means 2400..2524 MHz. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_rf_freq_set(0u, RADIANT_RF_INDEX_MAX));
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM,
		      radiant_channel_rf_freq_set(0u, RADIANT_RF_INDEX_MAX + 1u));

	/* CRC: the supported set is exactly {default}. Accepting and ignoring
	 * anything else gives a host a link that works and framing that does
	 * not. */
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM, radiant_channel_crc_mode_set(0u, 1u));

	/* Frequency-hop table: every entry is an RF index. */
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_freq_hop_table_set(0u, 0u, 57u,
						     RADIANT_RF_INDEX_MAX));
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM,
		      radiant_channel_freq_hop_table_set(0u, 0u, 57u, 125u));
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM,
		      radiant_channel_freq_hop_table_set(0u, 125u, 57u, 1u));

	/*
	 * Search waveform: PERMANENT LIMITATION, same shape as CRC mode above.
	 * Nothing in radiant_search.c switches duty cycle, so only the two
	 * values sdk-ant names - 316 default, 97 fast - are accepted; anything
	 * else, including the "do not use" custom range, is refused rather
	 * than stored and ignored.
	 */
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_search_waveform_set(
			      0u, RADIANT_CH_SEARCH_WAVEFORM_FAST));
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM, radiant_channel_search_waveform_set(0u, 200u));

	/* Proximity: 0..10, or 0x80 with a custom value; 11 is refused (out
	 * of range behaviour is unpublished, so refusing it is our choice).
	 * The rest is test_prox_search_*. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_search_set(0u, 0u, 0u, true));
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_prox_search_set(
			      0u, RADIANT_CH_PROX_THRESHOLD_MAX, 0u, true));
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM,
		      radiant_channel_prox_search_set(
			      0u, RADIANT_CH_PROX_THRESHOLD_MAX + 1u, 0u, true));

	/* Transmit power: 0..5, or anything at all behind the custom bit. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_tx_power_set(0u, 5u, 0u));
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM, radiant_channel_tx_power_set(0u, 6u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_tx_power_set(0u, 0x80u, 0x42u));

	radio_clean();
}

/*
 * A master's missed slot advances its clock, counts nothing, and never sends
 * it to search - unlike a slave, which has no peer to lose.
 *
 * The advance is what stops a dongle wedging: a master's t_next only moves on
 * a completed transmit, so a slot lost to contention leaves it in the past.
 * Without the advance, the adapter re-posts the pending master every pass,
 * the scheduler synchronously refuses the unreachable instant, and the
 * refusal re-triggers the same post - a hot loop with no fault, no log line
 * and no host response. One missed transmit was enough to enter it.
 */
ZTEST(radiant_channel, test_a_masters_missed_slot_advances_the_clock_and_nothing_else)
{
	radiant_time_t t0;
	radiant_time_t expected;
	uint32_t   i;

	up();
	t0 = radiant_radio_now();

	assign_and_id(0u, TYPE_MASTER);
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(0u, 0u, t0));

	/* Measured: the first slot is one period out, not zero. */
	expected = t0 + RADIANT_ANT_PLUS_PERIOD_US;
	zassert_equal(expected, radiant_channel_next_slot(0u));

	/* Well past the threshold that would send a slave to search. */
	for (i = 0u; i < (uint32_t)RADIANT_CHANNEL_RX_FAIL_TO_SEARCH + 4u; i++) {
		zassert_false(radiant_channel_on_slot_missed(0u, t0 + 999999u), "miss %u", i + 1u);

		expected += RADIANT_ANT_PLUS_PERIOD_US;
		zassert_equal(expected, radiant_channel_next_slot(0u), "transmit %u", i + 1u);

		zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(0u));
	}

	zassert_equal(0u, evt_count_of(0u, RADIANT_CH_EVENT_RX_FAIL_GO_TO_SEARCH));

	radio_clean();
}

/* ---------------------------------------------------------------------------
 * The measured one: a master does not transmit when you open it
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_channel, test_master_first_transmission_is_one_period_not_zero)
{
	static const uint8_t body[10] = { TEST_TRANSTYPE, RADIANT_CTRL_BROADCAST,
					  1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u };
	struct radiant_tx_req req;
	const struct fake_radio_arm *arm;
	uint32_t op = 0u;
	radiant_time_t t_open;
	radiant_time_t want;

	up();
	t_open = radiant_radio_now();

	assign_and_id(0u, TYPE_MASTER);
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_period_set(0u, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(0u, 0u, t_open));

	/* Measured, 8 of 8 runs (docs/ant-radio-link.md, "Master open-time"):
	 * MESG_OPEN_CHANNEL to the first EVENT_TX is one full channel period.
	 * A host expecting data immediately after opening a master waits one
	 * slot; that is correct behaviour, not latency to optimise away. */
	want = t_open + RADIANT_ANT_PLUS_PERIOD_US;
	zassert_equal(want, radiant_channel_next_slot(0u));
	zassert_not_equal(t_open, radiant_channel_next_slot(0u));

	/* Now prove a backend accepts that decision, rather than only that the
	 * arithmetic is right. This is what radiant_sched.c will do. */
	memset(&req, 0, sizeof(req));
	req.fmt = radiant_frame_format(RADIANT_FRAME_CFG_TRACKING);
	req.rf_index = RADIANT_RF_INDEX_ANT_PLUS;
	req.power.dbm = 0;
	/* A master transmits on its own channel ID (the same five bytes a
	 * slave filters on). Stated explicitly: on nRF a transmit with no
	 * address silently inherits whichever device the last rx window matched. */
	memcpy(req.addr, track_filter.addr, sizeof(req.addr));
	req.addr_len = track_filter.addr_len;
	req.body = body;
	req.body_len = (uint8_t)sizeof(body);
	req.t_sync_at = radiant_channel_next_slot(0u);
	zassert_equal(RADIANT_RADIO_OK_RC, radiant_radio_tx(&req, &op));
	radiant_channel_bind_op(0u, op);

	arm = fake_radio_last_arm();
	zassert_equal(FAKE_RADIO_ARM_TX, arm->kind);
	zassert_equal(want, arm->t_sync_at);
	zassert_mem_equal(arm->addr, track_filter.addr, RADIANT_FRAME_ADDR_LEN_TRACKING);

	fake_radio_advance_to(want + 1000u);

	zassert_equal(1u, n_terminal);
	zassert_equal(0u, n_terminal_stale);
	zassert_equal(-1, radiant_channel_op_owner(op));

	/* The next slot is one period after the one that just went out. */
	radiant_channel_on_slot(0u, want);
	zassert_equal(want + RADIANT_ANT_PLUS_PERIOD_US, radiant_channel_next_slot(0u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(0u, radiant_radio_now()));
	radio_clean();
}

ZTEST(radiant_channel, test_open_offset_phases_on_top_of_the_period)
{
	radiant_time_t t_open;

	up();
	t_open = radiant_radio_now();

	/* The offset phases on top of the period a master waits anyway, not in
	 * place of it - an offset of 0 meaning "transmit now" is falsified by
	 * the open-time measurement above. */
	assign_and_id(0u, TYPE_MASTER);
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(0u, 4096u, t_open));
	zassert_equal(t_open + 125000u + RADIANT_ANT_PLUS_PERIOD_US, radiant_channel_next_slot(0u));

	/* An offset is kept to the count, however close it lands to another
	 * master: the application asked for that phase. */
	assign_and_id(1u, TYPE_MASTER);
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(1u, 4097u, t_open));
	zassert_equal(radiant_channel_next_slot(0u) + 31u, radiant_channel_next_slot(1u));

	/* A slave's offset delays its first window and nothing else. */
	assign_and_id(2u, TYPE_SLAVE);
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(2u, 4096u, t_open));
	zassert_equal(t_open + 125000u, radiant_channel_next_slot(2u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(0u, t_open));
	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, t_open));
	zassert_equal(RADIANT_CH_OK, radiant_channel_close(2u, t_open));
	radio_clean();
}

/* A master of `counts`, opened at t with no offset; its first slot. */
static radiant_time_t open_master_at(uint8_t ch, uint16_t counts, radiant_time_t t)
{
	assign_and_id(ch, TYPE_MASTER);
	zassert_equal(RADIANT_CH_OK, radiant_channel_period_set(ch, counts));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(ch, 0u, t));
	return radiant_channel_next_slot(ch);
}

/* How close the slots of a and b ever come, on a grid of g us. */
static uint32_t slots_apart(uint8_t a, uint8_t b, uint32_t g)
{
	const radiant_time_t ta = radiant_channel_next_slot(a);
	const radiant_time_t tb = radiant_channel_next_slot(b);
	const uint32_t       d = (uint32_t)((ta > tb ? ta - tb : tb - ta) % g);

	return MIN(d, g - d);
}

ZTEST(radiant_channel, test_a_master_opened_beside_another_takes_the_middle_of_its_gap)
{
	const uint32_t p = (uint32_t)radiant_channel_counts_to_us(8070u);
	radiant_time_t t0;

	up();
	t0 = radiant_radio_now();
	/* Alone: one period, as ANT does. */
	zassert_equal(t0 + p, open_master_at(0u, 8070u, t0));
	/* At any moment, before the first one's first slot or later: half a period
	 * apart, and never before the one period or a second one after it. */
	for (uint32_t at = 0u; at < 2u * p; at += 1777u) {
		const radiant_time_t t = open_master_at(1u, 8070u, t0 + at);

		zassert_true(t >= t0 + at + p && t < t0 + at + 2u * p, "at %u", at);
		zassert_true(slots_apart(0u, 1u, p) >= p / 2u - p / 64u, "at %u: %u us apart",
			     at, slots_apart(0u, 1u, p));
		zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, t0 + at));
		zassert_equal(RADIANT_CH_OK, radiant_channel_unassign(1u));
	}
	zassert_equal(RADIANT_CH_OK, radiant_channel_close(0u, t0));
	radio_clean();
}

/* Eight masters opened at one instant: no pair nearer than a sixteenth of a period. */
ZTEST(radiant_channel, test_eight_masters_opened_together_spread_out)
{
	const uint32_t p = (uint32_t)radiant_channel_counts_to_us(8070u);
	radiant_time_t t0;

	RADIANT_TEST_FULL_TABLE();
	up();
	t0 = radiant_radio_now();
	for (uint8_t i = 0u; i < 8u; i++) {
		(void)open_master_at(i, 8070u, t0);
		for (uint8_t k = 0u; k < i; k++) {
			zassert_true(slots_apart(i, k, p) >= p / 8u - p / 64u,
				     "%u and %u: %u us apart", i, k, slots_apart(i, k, p));
		}
	}
	for (uint8_t i = 0u; i < 8u; i++) {
		zassert_equal(RADIANT_CH_OK, radiant_channel_close(i, t0));
	}
	radio_clean();
}

/* Related periods keep their phases too: the grid they share is what counts. */
ZTEST(radiant_channel, test_masters_of_related_periods_are_placed_on_their_shared_grid)
{
	static const uint16_t pair[][2] = {
		{8192u, 4096u}, {4096u, 8192u}, {8192u, 1024u}, {8190u, 5460u}, {273u, 273u},
	};

	up();
	for (size_t i = 0u; i < ARRAY_SIZE(pair); i++) {
		uint32_t             a = pair[i][0];
		uint32_t             b = pair[i][1];
		const radiant_time_t t0 = radiant_radio_now();
		uint32_t             g;

		while (b != 0u) {
			const uint32_t t = a % b;

			a = b;
			b = t;
		}
		g = (uint32_t)radiant_channel_counts_to_us(a);
		(void)open_master_at(0u, pair[i][0], t0);
		(void)open_master_at(1u, pair[i][1], t0 + 900u);
		zassert_true(slots_apart(0u, 1u, g) >= g / 2u - g / 16u, "%u beside %u: %u of %u us",
			     pair[i][1], pair[i][0], slots_apart(0u, 1u, g), g);
		for (uint8_t ch = 0u; ch < 2u; ch++) {
			zassert_equal(RADIANT_CH_OK, radiant_channel_close(ch, t0));
			zassert_equal(RADIANT_CH_OK, radiant_channel_unassign(ch));
		}
	}
	radio_clean();
}

/* What has no lasting phase to choose leaves the first slot where ANT has it: a master
 * whose period drifts through ours, a slave, and a master that is closed. */
ZTEST(radiant_channel, test_unrelated_channels_do_not_move_a_masters_first_slot)
{
	const uint32_t p = (uint32_t)radiant_channel_counts_to_us(8070u);
	radiant_time_t t0;

	up();
	t0 = radiant_radio_now();
	(void)open_master_at(0u, 8182u, t0);
	assign_and_id(1u, TYPE_SLAVE);
	zassert_equal(RADIANT_CH_OK, radiant_channel_period_set(1u, 8070u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(1u, 0u, t0));
	(void)open_master_at(2u, 8070u, t0);
	zassert_equal(RADIANT_CH_OK, radiant_channel_close(2u, t0));
	zassert_equal(t0 + 500u + p, open_master_at(3u, 8070u, t0 + 500u));

	/* And a slave opens at once, whatever masters there are. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, t0));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(1u, 0u, t0 + 700u));
	zassert_equal(t0 + 700u, radiant_channel_next_slot(1u));
	for (uint8_t ch = 0u; ch < 4u; ch++) {
		if (ch != 2u) {
			zassert_equal(RADIANT_CH_OK, radiant_channel_close(ch, t0));
		}
	}
	radio_clean();
}

/* What a backend may report of a transmit against the instant it was asked for: 1 us
 * early on nRF52840 and nRF5340, 2 on nRF54L15 (measured 2026-12-18 and 12-26). */
static const int32_t tx_reported[] = { -9, -2, -1, 0, 2 };

/* A master's grid is the one it opened with, 120 Hz, over 4000 slots and across 2^32 us:
 * sent, refused, missed, or taken by a transfer's packet 0 some slots ahead. */
ZTEST(radiant_channel, test_a_masters_grid_does_not_follow_its_transmits)
{
	const radiant_time_t p = radiant_channel_counts_to_us(273u);

	up();
	for (size_t e = 0u; e < ARRAY_SIZE(tx_reported); e++) {
		const radiant_time_t err = (radiant_time_t)(int64_t)tx_reported[e];
		const radiant_time_t t0 = radiant_radio_now();
		radiant_time_t       want = open_master_at(0u, 273u, t0);

		zassert_equal(t0 + p, want);
		for (uint32_t k = 0u; k < 4000u; k++) {
			if (k % 5u == 3u) {
				(void)radiant_channel_on_slot_denied(0u, want);
				want += p;
			} else if (k % 7u == 5u) {
				(void)radiant_channel_on_slot_missed(0u, want);
				want += p;
			} else if (k % 11u == 9u) {
				/* Packet 0, one to four slots ahead. */
				want += (k % 4u + 1u) * p;
				radiant_channel_on_slot(0u, want + err);
				want += p;
			} else {
				radiant_channel_on_slot(0u, want + err);
				want += p;
			}
			zassert_equal(want, radiant_channel_next_slot(0u),
				      "step %u, reported %d us off: %d us from the grid", k,
				      (int)tx_reported[e],
				      (int)(radiant_channel_next_slot(0u) - want));
		}
		/* The clock is past the slot already when its transmit reports: it
		 * stays, and no slot is skipped. */
		radiant_channel_catch_up(0u, want + 1u);
		radiant_channel_on_slot(0u, want + err);
		zassert_equal(want + p, radiant_channel_next_slot(0u));

		zassert_equal(RADIANT_CH_OK, radiant_channel_close(0u, t0));
		zassert_equal(RADIANT_CH_OK, radiant_channel_unassign(0u));
	}
	radio_clean();
}

/* Two masters of one period keep the phase they opened with, though only one of them is
 * refused slots: what place_master() counts on. */
ZTEST(radiant_channel, test_two_masters_keep_their_phase_when_one_is_refused)
{
	up();
	for (size_t e = 0u; e < ARRAY_SIZE(tx_reported); e++) {
		const radiant_time_t err = (radiant_time_t)(int64_t)tx_reported[e];
		const radiant_time_t t0 = radiant_radio_now();
		const radiant_time_t a = open_master_at(0u, 8070u, t0);
		const radiant_time_t apart = open_master_at(1u, 8070u, t0 + 900u) - a;

		for (uint32_t k = 0u; k < 4000u; k++) {
			radiant_channel_on_slot(0u, radiant_channel_next_slot(0u) + err);
			if (k % 3u == 0u) {
				(void)radiant_channel_on_slot_denied(1u, 0u);
			} else {
				radiant_channel_on_slot(1u, radiant_channel_next_slot(1u) + err);
			}
		}
		zassert_equal(apart, radiant_channel_next_slot(1u) - radiant_channel_next_slot(0u),
			      "reported %d us off: the phase moved by %d us", (int)tx_reported[e],
			      (int)(radiant_channel_next_slot(1u) -
				    radiant_channel_next_slot(0u) - apart));
		for (uint8_t ch = 0u; ch < 2u; ch++) {
			zassert_equal(RADIANT_CH_OK, radiant_channel_close(ch, t0));
			zassert_equal(RADIANT_CH_OK, radiant_channel_unassign(ch));
		}
	}
	radio_clean();
}

ZTEST(radiant_channel, test_earliest_slot_picks_the_soonest_open_channel)
{
	radiant_time_t t0;
	uint8_t which = 0xFFu;

	RADIANT_TEST_FULL_TABLE();

	up();
	t0 = radiant_radio_now();

	zassert_equal(RADIANT_TIME_NEVER, radiant_channel_earliest_slot(&which));

	assign_and_id(5u, TYPE_SLAVE);
	assign_and_id(9u, TYPE_SLAVE);
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(5u, 0u, t0 + 5000u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(9u, 0u, t0 + 1000u));

	zassert_equal(t0 + 1000u, radiant_channel_earliest_slot(&which));
	zassert_equal(9u, which);

	/* A CLOSING channel stops wanting the radio immediately, even though
	 * its clock still holds a time - arming one more window for it would
	 * produce the second in-flight operation that makes the close race
	 * hard. */
	(void)arm_rx_for(9u, t0 + 1000u, t0 + 2000u);
	zassert_equal(RADIANT_CH_OK, radiant_channel_close(9u, t0));
	zassert_equal(RADIANT_CH_STATE_CLOSING, radiant_channel_state_get(9u));
	zassert_equal(RADIANT_TIME_NEVER, radiant_channel_next_slot(9u));
	zassert_equal(t0 + 5000u, radiant_channel_earliest_slot(&which));
	zassert_equal(5u, which);

	zassert_equal(RADIANT_RADIO_OK_RC, radiant_radio_abort());
	zassert_equal(RADIANT_CH_STATE_ASSIGNED, radiant_channel_state_get(9u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_close(5u, t0));
	radio_clean();
}

/* ---------------------------------------------------------------------------
 * Search timeouts
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_channel, test_search_timeout_expiry_closes_the_channel)
{
	radiant_time_t t0;

	RADIANT_TEST_FULL_TABLE();

	up();
	t0 = radiant_radio_now();

	assign_and_id(4u, TYPE_SLAVE);
	/* One tick: 2.5 s. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_search_timeout_set(4u, 1u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_lp_search_timeout_set(4u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(4u, 0u, t0));

	zassert_equal(t0 + 2500000u, radiant_channel_search_deadline(4u));

	/* One microsecond short. */
	zassert_equal(0u, radiant_channel_tick(t0 + 2499999u));
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(4u));
	zassert_equal(0u, n_evts);

	/* And at it. Both events, in this order: a host library waits for
	 * RX_SEARCH_TIMEOUT to know the search failed and for CHANNEL_CLOSED
	 * to know it may unassign. */
	zassert_equal(1u, radiant_channel_tick(t0 + 2500000u));
	zassert_equal(2u, n_evts, "got %u", n_evts);
	zassert_equal(4u, evts[0].channel);
	zassert_equal(RADIANT_CH_EVENT_RX_SEARCH_TIMEOUT, evts[0].code);
	zassert_equal(4u, evts[1].channel);
	zassert_equal(RADIANT_CH_EVENT_CHANNEL_CLOSED, evts[1].code);

	zassert_equal(RADIANT_CH_STATE_ASSIGNED, radiant_channel_state_get(4u));
	zassert_equal(1u, radiant_channel_search_timeout_count());

	/* And it does not fire again. */
	zassert_equal(0u, radiant_channel_tick(t0 + 100000000u));
	zassert_equal(2u, n_evts);

	/* A channel closed by a search timeout is unassignable, which is the
	 * whole reason the close event is raised as well as the timeout. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_unassign(4u));

	radio_clean();
}

ZTEST(radiant_channel, test_search_timeout_budget_is_high_plus_low_priority)
{
	radiant_time_t t0;

	up();
	t0 = radiant_radio_now();

	assign_and_id(0u, TYPE_SLAVE);
	zassert_equal(RADIANT_CH_OK, radiant_channel_search_timeout_set(0u, 2u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_lp_search_timeout_set(0u, 3u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(0u, 0u, t0));

	/* Low priority runs after high priority expires, so the budget is the
	 * sum: 5 ticks = 12.5 s. */
	zassert_equal(t0 + 12500000u, radiant_channel_search_deadline(0u));
	zassert_equal(0u, radiant_channel_tick(t0 + 12499999u));
	zassert_equal(1u, radiant_channel_tick(t0 + 12500000u));

	/* 255 on either byte is "search forever", and it is the one value that
	 * is not a duration. */
	assign_and_id(1u, TYPE_SLAVE);
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_search_timeout_set(
			      1u, RADIANT_CHANNEL_SEARCH_INFINITE));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(1u, 0u, t0));
	zassert_equal(RADIANT_TIME_NEVER, radiant_channel_search_deadline(1u));
	zassert_equal(0u, radiant_channel_tick(t0 + 0xFFFFFFFFull));
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(1u));

	/* Both zero means the search has no budget at all and the next tick
	 * closes it, rather than leaving the channel in SEARCHING forever. */
	assign_and_id(2u, TYPE_SLAVE);
	zassert_equal(RADIANT_CH_OK, radiant_channel_search_timeout_set(2u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_lp_search_timeout_set(2u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(2u, 0u, t0));
	zassert_equal(1u, radiant_channel_tick(t0));
	zassert_equal(RADIANT_CH_STATE_ASSIGNED, radiant_channel_state_get(2u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, t0));
	radio_clean();
}

ZTEST(radiant_channel, test_extending_a_timeout_mid_search_does_not_restart_it)
{
	radiant_time_t t0;

	up();
	t0 = radiant_radio_now();

	assign_and_id(0u, TYPE_SLAVE);
	zassert_equal(RADIANT_CH_OK, radiant_channel_search_timeout_set(0u, 2u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(0u, 0u, t0));
	zassert_equal(t0 + 5000000u, radiant_channel_search_deadline(0u));

	/* Four seconds in, the host doubles the timeout. The deadline is
	 * re-derived from when the search BEGAN, so the channel now gives up
	 * at 10 s and not at 14 s. A restart would let a host that polls the
	 * setting keep a channel searching forever without meaning to. */
	zassert_equal(0u, radiant_channel_tick(t0 + 4000000u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_search_timeout_set(0u, 4u));
	zassert_equal(t0 + 10000000u, radiant_channel_search_deadline(0u));
	zassert_equal(0u, radiant_channel_tick(t0 + 9999999u));
	zassert_equal(1u, radiant_channel_tick(t0 + 10000000u));

	radio_clean();
}

ZTEST(radiant_channel, test_search_timeout_with_an_operation_in_flight_defers)
{
	radiant_time_t t0;
	uint32_t op;

	up();
	t0 = radiant_radio_now();

	assign_and_id(0u, TYPE_SLAVE);
	zassert_equal(RADIANT_CH_OK, radiant_channel_search_timeout_set(0u, 1u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(0u, 0u, t0));

	op = arm_rx_for(0u, t0 + 1000u, t0 + 4000000u);

	/* The deadline passes while the window is still open. */
	fake_radio_advance_to(t0 + 2500000u);
	zassert_equal(1u, radiant_channel_tick(radiant_radio_now()));

	/* RX_SEARCH_TIMEOUT now; CHANNEL_CLOSED when the operation ends. */
	zassert_equal(RADIANT_CH_STATE_CLOSING, radiant_channel_state_get(0u));
	zassert_equal(1u, evt_count_of(0u, RADIANT_CH_EVENT_RX_SEARCH_TIMEOUT));
	zassert_equal(0u, evt_count_of(0u, RADIANT_CH_EVENT_CHANNEL_CLOSED));
	zassert_equal(0, radiant_channel_op_owner(op));

	zassert_equal(RADIANT_RADIO_OK_RC, radiant_radio_abort());

	zassert_equal(RADIANT_CH_STATE_ASSIGNED, radiant_channel_state_get(0u));
	zassert_equal(1u, evt_count_of(0u, RADIANT_CH_EVENT_CHANNEL_CLOSED));
	zassert_equal(0u, n_terminal_stale);

	radio_clean();
}

/* ---------------------------------------------------------------------------
 * Close with an operation in flight, and the late event that follows
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_channel, test_close_with_an_operation_in_flight)
{
	radiant_time_t t0;
	uint32_t op;
	uint8_t status = 0u;

	up();
	t0 = radiant_radio_now();

	assign_and_id(2u, TYPE_SLAVE);
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(2u, 0u, t0));
	op = arm_rx_for(2u, t0 + 1000u, t0 + 500000u);

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(2u, t0));
	zassert_equal(RADIANT_CH_STATE_CLOSING, radiant_channel_state_get(2u));

	/* While CLOSING the channel reports the state it is leaving, not
	 * ASSIGNED - reporting ASSIGNED would tell a host it may unassign a
	 * channel that radiant_channel_unassign() then refuses. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_status_get(2u, &status));
	zassert_equal((uint8_t)(TYPE_SLAVE | RADIANT_CH_STATUS_SEARCHING), status,
		      "status 0x%02x", status);

	zassert_equal(0u, evt_count_of(2u, RADIANT_CH_EVENT_CHANNEL_CLOSED));
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_unassign(2u));
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_open(2u, 0u, t0));
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE, radiant_channel_close(2u, t0));
	/* 0x5B's in-place change waits for the close like unassign does. */
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE,
		      radiant_channel_ext_assign_set(2u, 0x01u));
	zassert_equal(0u, radiant_channel_ext_assign_get(2u),
		      "a refused ext assign change still changed the byte");

	/* The abort delivers the terminal event before it returns (the HAL
	 * guarantees it), and that event is what completes the close. */
	zassert_equal(RADIANT_RADIO_OK_RC, radiant_radio_abort());
	zassert_equal(1u, n_terminal);
	zassert_equal(0u, n_terminal_stale);

	zassert_equal(RADIANT_CH_STATE_ASSIGNED, radiant_channel_state_get(2u));
	zassert_equal(1u, evt_count_of(2u, RADIANT_CH_EVENT_CHANNEL_CLOSED));
	zassert_equal(-1, radiant_channel_op_owner(op));
	zassert_equal(RADIANT_CH_OK, radiant_channel_ext_assign_set(2u, 0x01u));
	zassert_equal(0x01u, radiant_channel_ext_assign_get(2u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_unassign(2u));

	radio_clean();
}

ZTEST(radiant_channel, test_late_terminal_event_after_reopen_is_stale)
{
	radiant_time_t t0;
	uint32_t op_old;
	uint32_t op_new;

	RADIANT_TEST_FULL_TABLE();

	up();
	t0 = radiant_radio_now();

	assign_and_id(6u, TYPE_SLAVE);
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(6u, 0u, t0));
	op_old = arm_rx_for(6u, t0 + 1000u, t0 + 500000u);

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(6u, t0));
	zassert_equal(RADIANT_RADIO_OK_RC, radiant_radio_abort());
	zassert_equal(RADIANT_CH_STATE_ASSIGNED, radiant_channel_state_get(6u));

	/* Reopen immediately. This is the close-then-reopen race: the old
	 * operation is gone, a new one is armed, and the two must never be
	 * confused. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(6u, 0u, radiant_radio_now()));
	op_new = arm_rx_for(6u, radiant_radio_now() + 1000u,
			    radiant_radio_now() + 500000u);
	zassert_not_equal(op_old, op_new);
	zassert_equal(6, radiant_channel_op_owner(op_new));

	/* Now the late event: on real hardware the frame was already in the
	 * receiver's pipeline when the abort ran, so it arrives after the core
	 * moved on. The mock never produces this unprompted. */
	zassert_equal(0u, radiant_channel_stale_op_count());
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_inject_late_tx(op_old,
						RADIANT_RADIO_STATUS_ABORTED));

	zassert_equal(1u, radiant_channel_stale_op_count());
	zassert_equal(1u, n_terminal_stale);

	/* And nothing about the live channel moved. */
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(6u));
	zassert_equal(6, radiant_channel_op_owner(op_new));
	zassert_equal(1u, evt_count_of(6u, RADIANT_CH_EVENT_CHANNEL_CLOSED));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(6u, radiant_radio_now()));
	zassert_equal(RADIANT_RADIO_OK_RC, radiant_radio_abort());
	radio_clean();
}

ZTEST(radiant_channel, test_op_zero_never_owns_a_channel)
{
	/*
	 * radiant_radio_tx()/rx() only ever hand out non-zero ids, so 0 is the
	 * cleared binding. If it could match, every idle channel would claim
	 * every event whose op failed to be recorded - which is exactly the
	 * bug the op id exists to prevent, arriving through the back door.
	 */
	zassert_equal(-1, radiant_channel_op_owner(0u));

	assign_and_id(0u, TYPE_SLAVE);
	zassert_equal(-1, radiant_channel_op_owner(0u));

	radiant_channel_bind_op(0u, 77u);
	zassert_equal(0, radiant_channel_op_owner(77u));
	zassert_equal(-1, radiant_channel_op_owner(0u));

	radiant_channel_bind_op(0u, 0u);
	zassert_equal(-1, radiant_channel_op_owner(77u));
	zassert_equal(-1, radiant_channel_op_owner(0u));

	radio_clean();
}

/* ---------------------------------------------------------------------------
 * The adaptive window guard
 *
 * radiant_channel_guard_us() opens a narrower-than-worst-case receive window
 * once a master has earned it. Tests here guard the failure direction:
 * narrowing on no evidence, or past the floor. A too-narrow window fails
 * silently (radiant_radio_hal.h) - yield drops at the same order as the
 * bench's own collision floor, no error raised - so a bug here looks like a
 * bad afternoon on the bench. fake_radio's virtual clock makes it
 * deterministic: t_sync is whatever a test says it is, to the microsecond.
 * ---------------------------------------------------------------------------
 */

/* Drive `n` clean consecutive slots whose t_sync lands `err` microseconds LATE
 * against the channel's own prediction, and return the last t_sync used. */
static radiant_time_t clean_slots(uint8_t ch, uint32_t n, int32_t err)
{
	radiant_time_t t_sync = 0u;
	uint32_t i;

	for (i = 0u; i < n; i++) {
		radiant_time_t predicted = radiant_channel_next_slot(ch);

		zassert_not_equal(RADIANT_TIME_NEVER, predicted, "slot %u", i);
		t_sync = (err >= 0) ? (predicted + (radiant_time_t)err)
				    : (predicted - (radiant_time_t)(-err));
		radiant_channel_on_slot(ch, t_sync);
	}
	return t_sync;
}

static void acquire_slave(uint8_t ch, radiant_time_t t0)
{
	struct radiant_channel_id acquired = { TEST_DEVNUM, TEST_DEVTYPE,
					   TEST_TRANSTYPE };

	assign_and_id(ch, TYPE_SLAVE);
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(ch, 0u, t0));
	radiant_channel_on_acquired(ch, &acquired, t0);
}

ZTEST(radiant_channel, test_guard_converges_toward_the_floor_on_a_clean_master)
{
	radiant_time_t t0;

	up();
	t0 = radiant_radio_now();
	acquire_slave(1u, t0);

	/* An exactly periodic master: zero residual, for ever. The guard still
	 * cannot go below the floor, and the floor is deliberately eleven times
	 * the residual this bench actually measures. */
	(void)clean_slots(1u, 64u, 0);

	zassert_equal(RADIANT_CHANNEL_GUARD_MIN_US, radiant_channel_guard_us(1u));
	zassert_equal(0u, radiant_channel_residual_us(1u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	radio_clean();
}

ZTEST(radiant_channel, test_guard_is_the_ceiling_until_the_estimator_has_locked)
{
	radiant_time_t t0;
	uint32_t i;

	up();
	t0 = radiant_radio_now();
	acquire_slave(1u, t0);

	/* One clean slot is one sample, and a window sized from one sample is
	 * sized from luck - so every slot up to the lock threshold still gets
	 * the wide window, even once the estimator has a good-looking average. */
	for (i = 0u; i < RADIANT_CHANNEL_GUARD_LOCK_SLOTS; i++) {
		zassert_equal(RADIANT_CHANNEL_GUARD_MAX_US,
			      radiant_channel_guard_us(1u),
			      "%u clean", i);
		zassert_equal(0u, radiant_channel_residual_us(1u));
		(void)clean_slots(1u, 1u, 4);
	}

	zassert_true(radiant_channel_guard_us(1u) < RADIANT_CHANNEL_GUARD_MAX_US);

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	radio_clean();
}

ZTEST(radiant_channel, test_guard_is_the_ceiling_immediately_after_acquisition)
{
	struct radiant_channel_id acquired = { TEST_DEVNUM, TEST_DEVTYPE,
					   TEST_TRANSTYPE };
	radiant_time_t t0;

	up();
	t0 = radiant_radio_now();
	acquire_slave(1u, t0);
	(void)clean_slots(1u, 64u, 0);
	zassert_equal(RADIANT_CHANNEL_GUARD_MIN_US, radiant_channel_guard_us(1u));

	/* A re-acquired channel may be looking at a different sensor entirely
	 * (a wildcard ID), so the previous master's clock is not evidence about
	 * this one - and the first window after acquisition can least afford
	 * a guess. */
	while (!radiant_channel_on_slot_missed(1u, radiant_radio_now())) {
		/* until RX_FAIL_GO_TO_SEARCH */
	}
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(1u));
	zassert_equal(RADIANT_CHANNEL_GUARD_MAX_US, radiant_channel_guard_us(1u));

	radiant_channel_on_acquired(1u, &acquired, t0 + 9000000u);
	zassert_equal(RADIANT_CHANNEL_GUARD_MAX_US, radiant_channel_guard_us(1u));
	zassert_equal(0u, radiant_channel_residual_us(1u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	radio_clean();
}

ZTEST(radiant_channel, test_guard_widens_by_one_drift_quantum_per_miss)
{
	radiant_time_t t0;
	uint32_t narrow;
	uint8_t i;

	up();
	t0 = radiant_radio_now();
	acquire_slave(1u, t0);
	(void)clean_slots(1u, 64u, 0);

	narrow = radiant_channel_guard_us(1u);
	zassert_equal(RADIANT_CHANNEL_GUARD_MIN_US, narrow);

	/* Each miss extrapolates the prediction one more period with no fresh
	 * sync, so each is charged at the spec's worst case - a failing link
	 * reopens the wide window on its own, one period at a time. The window
	 * after the second miss also looks for a master that moved: that one
	 * window, 2 x 400 us longer, is all a lost sensor costs more. */
	for (i = 1u; i < RADIANT_CHANNEL_RX_FAIL_TO_SEARCH; i++) {
		zassert_false(radiant_channel_on_slot_missed(1u, radiant_radio_now()));
		zassert_equal(narrow + (uint32_t)i * RADIANT_CHANNEL_DRIFT_WORST_US +
				      (i == 2u ? RADIANT_CHANNEL_GUARD_MAX_US : 0u),
			      radiant_channel_guard_us(1u),
			      "%u miss", i);
	}

	/* And a slot heard again clears the miss count, so the guard comes
	 * straight back down rather than staying wide until something resets
	 * it. */
	(void)clean_slots(1u, 1u, 0);
	zassert_equal(narrow, radiant_channel_guard_us(1u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	radio_clean();
}

/* Heart-rate strap #11625 (archive/benchmarks/2026-12-26-strap-jumps/): it runs
 * 32 us a slot fast, and each slot in which a watch sends it a request brings its
 * next frame another 92 us forward, four slots in a row. `first_denied`: the first
 * short slot is lost to another radio stack instead of the air. Returns how many
 * slots were lost until the channel followed again; the slots after stay heard. */
static uint32_t strap_jump(bool first_denied)
{
	radiant_time_t t;
	radiant_time_t period;
	uint32_t lost = 0u;
	uint32_t k;

	up();
	t = radiant_radio_now();
	acquire_slave(1u, t);
	period = radiant_channel_next_slot(1u) - t;
	t = clean_slots(1u, 64u, -32);

	for (k = 0u; k < 44u; k++) {
		radiant_time_t due = radiant_channel_next_slot(1u);
		uint32_t guard = radiant_channel_guard_us(1u);

		t += period - 32u - (k < 4u ? 92u : 0u);
		if (k == 0u && first_denied) {
			(void)radiant_channel_on_slot_denied(1u, due);
			lost++;
		} else if (k == 0u || t + guard < due || t > due + guard) {
			zassert_false(radiant_channel_on_slot_missed(1u, due + guard),
				      "back to search at slot %u", k);
			lost++;
		} else {
			radiant_channel_on_slot(1u, t);
		}
	}
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	radio_clean();
	return lost;
}

ZTEST(radiant_channel, test_a_master_that_moves_its_slots_is_found_after_two_misses)
{
	zassert_equal(2u, strap_jump(false));
}

ZTEST(radiant_channel, test_a_master_that_moves_during_a_denied_slot_is_found_too)
{
	/* The denied slot and the two misses after it. */
	zassert_equal(3u, strap_jump(true));
}

ZTEST(radiant_channel, test_a_master_at_the_full_tolerance_limit_is_still_caught)
{
	radiant_time_t t0;
	uint32_t guard;

	up();
	t0 = radiant_radio_now();
	acquire_slave(1u, t0);

	/* +/-50 ppm at each end is +/-25 us per ANT+ period, so a master at the
	 * tolerance limit lands 25 us off every slot - the window still has to
	 * contain it. */
	(void)clean_slots(1u, 64u, (int32_t)RADIANT_CHANNEL_DRIFT_WORST_US);

	guard = radiant_channel_guard_us(1u);
	zassert_true(guard > RADIANT_CHANNEL_DRIFT_WORST_US);
	zassert_true(guard <= RADIANT_CHANNEL_GUARD_MAX_US);
	zassert_within(RADIANT_CHANNEL_DRIFT_WORST_US, radiant_channel_residual_us(1u), 2u);

	/* The same master running early rather than late is the same error. */
	(void)clean_slots(1u, 64u, -(int32_t)RADIANT_CHANNEL_DRIFT_WORST_US);
	zassert_within(RADIANT_CHANNEL_DRIFT_WORST_US, radiant_channel_residual_us(1u), 2u);

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	radio_clean();
}

ZTEST(radiant_channel, test_guard_never_goes_below_the_floor_for_any_residual)
{
	static const int32_t adversarial[] = {
		0, 1, -1, 25, -25, 400, -400, 3, 100000, -3, 0, 0, 7, -60000,
		2, 2, 2, 40000, 0, -2, 12, 12, 12, 5, 5, 5, 5, 5,
	};
	radiant_time_t t0;
	uint32_t i;
	uint32_t j;

	up();
	t0 = radiant_radio_now();
	acquire_slave(1u, t0);

	/* Walks the estimator through residuals from zero to most of a period,
	 * both directions, checking after every one: never below the floor,
	 * never above the ceiling - the entire safety argument. */
	for (j = 0u; j < 4u; j++) {
		for (i = 0u; i < ARRAY_SIZE(adversarial); i++) {
			uint32_t guard;

			(void)clean_slots(1u, 1u, adversarial[i]);
			guard = radiant_channel_guard_us(1u);
			zassert_true(guard >= RADIANT_CHANNEL_GUARD_MIN_US,
				     "guard %u res %d", guard, adversarial[i]);
			zassert_true(guard <= RADIANT_CHANNEL_GUARD_MAX_US,
				     "guard %u res %d", guard, adversarial[i]);
		}
	}

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	radio_clean();
}

ZTEST(radiant_channel, test_a_slot_after_a_miss_is_not_fed_to_the_estimator)
{
	radiant_time_t t0;
	radiant_time_t predicted;

	up();
	t0 = radiant_radio_now();
	acquire_slave(1u, t0);
	(void)clean_slots(1u, 64u, 0);
	zassert_equal(0u, radiant_channel_residual_us(1u));

	/* Miss four slots, then hear one 90 us off - four periods of drift, not
	 * one. Averaging it in would size the window from link loss rather
	 * than clock quality; the miss term already covers it at the spec bound. */
	zassert_false(radiant_channel_on_slot_missed(1u, radiant_radio_now()));
	zassert_false(radiant_channel_on_slot_missed(1u, radiant_radio_now()));
	zassert_false(radiant_channel_on_slot_missed(1u, radiant_radio_now()));
	zassert_false(radiant_channel_on_slot_missed(1u, radiant_radio_now()));

	predicted = radiant_channel_next_slot(1u);
	radiant_channel_on_slot(1u, predicted + 90u);

	zassert_equal(0u, radiant_channel_residual_us(1u));
	zassert_equal(RADIANT_CHANNEL_GUARD_MIN_US, radiant_channel_guard_us(1u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	radio_clean();
}

/* ---------------------------------------------------------------------------
 * Denial - the radio lent to another protocol stack
 *
 * A window that never opened says nothing about the sensor: it must not take
 * a live channel off the air or be reported as an RX failure, but it does
 * cost a period of extrapolation with no fresh sync, so the guard must be
 * charged exactly as a miss charges it. Getting either half alone is a
 * plausible-looking bug.
 * ---------------------------------------------------------------------------
 */

/* The denial count at which the guard first reaches ceiling from floor, one
 * drift quantum each (12 with current constants) - derived rather than
 * hardcoded so a constant change moves the test instead of breaking it. */
#define DENIALS_TO_CEILING                                    \
	((RADIANT_CHANNEL_GUARD_MAX_US - RADIANT_CHANNEL_GUARD_MIN_US) / \
	 RADIANT_CHANNEL_DRIFT_WORST_US)

ZTEST(radiant_channel, test_denied_slots_widen_the_guard_and_never_leave_tracking)
{
	radiant_time_t t0;
	uint32_t prev;
	uint32_t i;

	up();
	t0 = radiant_radio_now();
	acquire_slave(1u, t0);
	(void)clean_slots(1u, 64u, 0);
	zassert_equal(RADIANT_CHANNEL_GUARD_MIN_US, radiant_channel_guard_us(1u));

	/* Twelve denials is half again what RX_FAIL_TO_SEARCH allows in misses;
	 * a channel treating the two alike would already be SEARCHING. The
	 * guard is checked against an arithmetic expectation rather than "it
	 * went up", since both failure directions (too narrow, too wide) are
	 * silent. */
	prev = 0u;
	for (i = 1u; i <= DENIALS_TO_CEILING; i++) {
		uint32_t expect = RADIANT_CHANNEL_GUARD_MIN_US +
				  i * RADIANT_CHANNEL_DRIFT_WORST_US;
		uint32_t guard;

		zassert_false(radiant_channel_on_slot_denied(1u, radiant_radio_now()),
			      "denial %u", i);
		zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u));
		zassert_equal((uint8_t)i, radiant_channel_denied_count(1u));

		guard = radiant_channel_guard_us(1u);
		zassert_equal(expect, guard, "denial %u", i);
		zassert_true(guard >= prev, "slot %u", i);
		prev = guard;
	}

	zassert_equal(RADIANT_CHANNEL_GUARD_MAX_US, prev);

	/* From the twelfth denial on it stays at the ceiling; the clamp is why
	 * RADIANT_CHANNEL_DENY_TO_SEARCH is needed at all - past this point
	 * extra denials accumulate disagreement the window no longer covers. */
	for (; i < RADIANT_CHANNEL_DENY_TO_SEARCH; i++) {
		zassert_false(radiant_channel_on_slot_denied(1u, radiant_radio_now()),
			      "denial %u", i);
		zassert_equal(RADIANT_CHANNEL_GUARD_MAX_US, radiant_channel_guard_us(1u));
	}

	/* No host ever heard about any of it. */
	zassert_equal(0u, evt_count_of(1u, RADIANT_CH_EVENT_RX_FAIL_GO_TO_SEARCH));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	radio_clean();
}

ZTEST(radiant_channel, test_a_denial_run_past_the_bound_does_go_back_to_search)
{
	radiant_time_t t0;
	uint32_t i;

	up();
	t0 = radiant_radio_now();
	acquire_slave(1u, t0);
	(void)clean_slots(1u, 64u, 0);

	/* The bound states that a channel stops claiming to track once its
	 * window provably cannot contain the master. Under a working arbiter it
	 * never fires; if it does, the arbiter is broken - which is why denials
	 * are counted apart from misses. */
	for (i = 1u; i < RADIANT_CHANNEL_DENY_TO_SEARCH; i++) {
		zassert_false(radiant_channel_on_slot_denied(1u, radiant_radio_now()));
	}

	zassert_true(radiant_channel_on_slot_denied(1u, radiant_radio_now()));
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(1u));
	zassert_equal(1u, evt_count_of(1u, RADIANT_CH_EVENT_RX_FAIL_GO_TO_SEARCH));
	zassert_equal(0u, radiant_channel_denied_count(1u));
	zassert_equal(RADIANT_CHANNEL_GUARD_MAX_US, radiant_channel_guard_us(1u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	radio_clean();
}

ZTEST(radiant_channel, test_a_slot_after_a_denial_run_is_not_fed_to_the_estimator)
{
	radiant_time_t t0;
	radiant_time_t predicted;
	uint32_t i;

	up();
	t0 = radiant_radio_now();
	acquire_slave(1u, t0);
	(void)clean_slots(1u, 64u, 0);
	zassert_equal(0u, radiant_channel_residual_us(1u));

	/* After a run of denials the prediction is extrapolated once per
	 * denial, so the 260 us residual below is twenty periods of drift, not
	 * one. Feeding that to the EWMA would clamp the guard at the ceiling and
	 * decay it back over ~8 slots - a perfectly healthy link running
	 * maximally wide for two seconds after every busy patch elsewhere. */
	for (i = 0u; i < 10u; i++) {
		zassert_false(radiant_channel_on_slot_denied(1u, radiant_radio_now()));
	}

	predicted = radiant_channel_next_slot(1u);
	radiant_channel_on_slot(1u, predicted + 260u);

	zassert_equal(0u, radiant_channel_residual_us(1u));
	zassert_equal(0u, radiant_channel_denied_count(1u));
	zassert_equal(RADIANT_CHANNEL_GUARD_MIN_US, radiant_channel_guard_us(1u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	radio_clean();
}

ZTEST(radiant_channel, test_denials_and_misses_are_charged_at_the_same_weight)
{
	radiant_time_t t0;

	up();
	t0 = radiant_radio_now();
	acquire_slave(1u, t0);
	(void)clean_slots(1u, 64u, 0);

	/* Interleaved: the two counters run at the same time and the guard is a
	 * function of their sum, so charging only one would pass every
	 * single-counter test above and still open too narrow here. */
	zassert_false(radiant_channel_on_slot_denied(1u, radiant_radio_now()));
	zassert_false(radiant_channel_on_slot_missed(1u, radiant_radio_now()));
	zassert_false(radiant_channel_on_slot_denied(1u, radiant_radio_now()));
	zassert_false(radiant_channel_on_slot_missed(1u, radiant_radio_now()));

	/* Two of the four are misses, so this is also the longer window after
	 * two misses - and a third denial ends it. */
	zassert_equal(RADIANT_CHANNEL_GUARD_MIN_US +
			      4u * RADIANT_CHANNEL_DRIFT_WORST_US +
			      RADIANT_CHANNEL_GUARD_MAX_US,
		      radiant_channel_guard_us(1u));
	zassert_false(radiant_channel_on_slot_denied(1u, radiant_radio_now()));
	zassert_equal(RADIANT_CHANNEL_GUARD_MIN_US +
			      5u * RADIANT_CHANNEL_DRIFT_WORST_US,
		      radiant_channel_guard_us(1u));

	/* And a master is untouched by either: it advances its slot and counts
	 * nothing, because it has nothing to hear and nowhere to go back to. */
	assign_and_id(2u, TYPE_MASTER);
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(2u, 0u, t0));
	zassert_false(radiant_channel_on_slot_denied(2u, radiant_radio_now()));
	zassert_equal(0u, radiant_channel_denied_count(2u));
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(2u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	zassert_equal(RADIANT_CH_OK, radiant_channel_close(2u, radiant_radio_now()));
	radio_clean();
}

ZTEST(radiant_channel, test_a_denied_slot_advances_the_clock_by_exactly_one_period)
{
	radiant_time_t t0;
	radiant_time_t before_slot;
	radiant_time_t period;

	up();
	t0 = radiant_radio_now();
	acquire_slave(1u, t0);

	/* acquire_slave() anchors t_next one period after t0, so the period is
	 * read off the channel rather than assumed from a constant this helper
	 * never sets. */
	before_slot = radiant_channel_next_slot(1u);
	period = before_slot - t0;
	zassert_true(period > 0u);

	/* Advances from the slot that was lost, not from `now` - the same rule
	 * a miss keeps, since advancing from `now` would let scheduler latency
	 * walk the phase away one late notification at a time. `now` is passed
	 * far ahead here so an implementation that advanced from it would fail. */
	zassert_false(radiant_channel_on_slot_denied(1u, t0 + 999999u));
	zassert_equal(before_slot + period, radiant_channel_next_slot(1u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	radio_clean();
}

ZTEST(radiant_channel, test_the_guard_floor_can_be_raised_but_never_lowered)
{
	radiant_time_t t0;

	up();
	t0 = radiant_radio_now();
	acquire_slave(1u, t0);
	(void)clean_slots(1u, 64u, 0);
	zassert_equal(RADIANT_CHANNEL_GUARD_MIN_US, radiant_channel_guard_us(1u));

	radiant_channel_guard_floor_set(RADIANT_CHANNEL_GUARD_MIN_US + 60u);
	zassert_equal(RADIANT_CHANNEL_GUARD_MIN_US + 60u, radiant_channel_guard_us(1u));

	/* A caller may not talk the core into a narrower window than its own
	 * minimum, however politely it asks. */
	radiant_channel_guard_floor_set(1u);
	zassert_equal(RADIANT_CHANNEL_GUARD_MIN_US + 60u, radiant_channel_guard_us(1u));
	radiant_channel_guard_floor_set(0u);
	zassert_equal(RADIANT_CHANNEL_GUARD_MIN_US + 60u, radiant_channel_guard_us(1u));

	/*
	 * Pinning the floor at the ceiling switches the whole mechanism off,
	 * which is what a backend whose t_sync is inferred rather than captured
	 * gets. No flag, no branch anywhere else.
	 */
	radiant_channel_guard_floor_set(RADIANT_CHANNEL_GUARD_MAX_US);
	zassert_equal(RADIANT_CHANNEL_GUARD_MAX_US, radiant_channel_guard_us(1u));
	radiant_channel_guard_floor_set(0xFFFFu);
	zassert_equal(RADIANT_CHANNEL_GUARD_MAX_US, radiant_channel_guard_us(1u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	radio_clean();
}

ZTEST(radiant_channel, test_guard_is_the_ceiling_for_channels_with_no_estimator)
{
	radiant_time_t t0;

	RADIANT_TEST_FULL_TABLE();

	up();
	t0 = radiant_radio_now();

	/* Out of range, unassigned, assigned-but-closed and searching. None of
	 * them has heard a master, so none of them gets a narrow window. */
	zassert_equal(RADIANT_CHANNEL_GUARD_MAX_US,
		      radiant_channel_guard_us(RADIANT_CHANNEL_COUNT));
	zassert_equal(0u, radiant_channel_residual_us(RADIANT_CHANNEL_COUNT));
	zassert_equal(RADIANT_CHANNEL_GUARD_MAX_US, radiant_channel_guard_us(5u));

	assign_and_id(5u, TYPE_SLAVE);
	zassert_equal(RADIANT_CHANNEL_GUARD_MAX_US, radiant_channel_guard_us(5u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(5u, 0u, t0));
	zassert_equal(RADIANT_CHANNEL_GUARD_MAX_US, radiant_channel_guard_us(5u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(5u, radiant_radio_now()));
	radio_clean();
}

ZTEST(radiant_channel, test_each_channel_estimates_its_own_master)
{
	radiant_time_t t0;

	up();
	t0 = radiant_radio_now();

	acquire_slave(1u, t0);
	acquire_slave(2u, t0);

	/* Channel 1 hears a well-behaved master; channel 2 hears one at the
	 * tolerance limit. The estimator is per channel because the masters
	 * are, and a shared one would size both windows from whichever sensor
	 * happened to be worse. */
	(void)clean_slots(1u, 64u, 0);
	(void)clean_slots(2u, 64u, 200);

	zassert_equal(RADIANT_CHANNEL_GUARD_MIN_US, radiant_channel_guard_us(1u));
	zassert_true(radiant_channel_guard_us(2u) > radiant_channel_guard_us(1u));
	zassert_within(200u, radiant_channel_residual_us(2u), 8u);
	zassert_equal(0u, radiant_channel_residual_us(1u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	zassert_equal(RADIANT_CH_OK, radiant_channel_close(2u, radiant_radio_now()));
	radio_clean();
}

/* ---------------------------------------------------------------------------
 * Stack reset
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_channel, test_stack_reset_closes_and_unassigns_everything)
{
	radiant_time_t t0;
	uint8_t i;
	uint8_t status = 0xFFu;

	RADIANT_TEST_FULL_TABLE();

	up();
	t0 = radiant_radio_now();

	for (i = 0u; i < 8u; i++) {
		assign_and_id(i, (i & 1u) ? TYPE_MASTER : TYPE_SLAVE);
		zassert_equal(RADIANT_CH_OK, radiant_channel_open(i, 0u, t0));
	}
	/* Channels 8 and 9 are assigned but never opened; they must be
	 * unassigned by the reset without a close event, because they were
	 * never on air and a host that saw one would think it missed
	 * something. */
	assign_and_id(8u, TYPE_SLAVE);
	assign_and_id(9u, TYPE_MASTER);

	n_evts = 0u;
	radiant_channel_reset_all();

	zassert_equal(8u, n_evts, "got %u", n_evts);
	for (i = 0u; i < 8u; i++) {
		zassert_equal(1u, evt_count_of(i, RADIANT_CH_EVENT_CHANNEL_CLOSED),
			      "channel %u", i);
	}

	for (i = 0u; i < RADIANT_CHANNEL_COUNT; i++) {
		zassert_equal(RADIANT_CH_STATE_UNASSIGNED,
			      radiant_channel_state_get(i), "channel %u", i);
		zassert_equal(RADIANT_CH_OK, radiant_channel_status_get(i, &status));
		zassert_equal(0x00u, status, "channel %u status 0x%02x", i, status);
	}

	radio_clean();
}

ZTEST(radiant_channel, test_reset_orphans_an_operation_and_the_event_is_stale)
{
	radiant_time_t t0;
	uint32_t op;

	up();
	t0 = radiant_radio_now();

	assign_and_id(0u, TYPE_SLAVE);
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(0u, 0u, t0));
	op = arm_rx_for(0u, t0 + 1000u, t0 + 500000u);

	radiant_channel_reset_all();
	zassert_equal(RADIANT_CH_STATE_UNASSIGNED, radiant_channel_state_get(0u));
	zassert_equal(-1, radiant_channel_op_owner(op));

	/*
	 * radiant_sched.c is required to abort before resetting; this is what
	 * happens when the terminal event lands afterwards. It is the same
	 * path a late event takes, which is the point of having only one.
	 */
	zassert_equal(RADIANT_RADIO_OK_RC, radiant_radio_abort());
	zassert_equal(1u, n_terminal);
	zassert_equal(1u, n_terminal_stale);
	zassert_equal(1u, radiant_channel_stale_op_count());

	radio_clean();
}

/* ---------------------------------------------------------------------------
 * Configuration round-trips
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_channel, test_configuration_round_trips_and_defaults)
{
	uint8_t table[3] = { 0u, 0u, 0u };
	uint16_t u16 = 0u;
	uint8_t a = 0u;
	uint8_t b = 0u;

	up();

	/* Defaults, on a freshly assigned channel. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(0u, TYPE_SLAVE, 0u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_period_get(0u, &u16));
	zassert_equal(RADIANT_CHANNEL_PERIOD_ANT_PLUS, u16);
	zassert_equal(RADIANT_CH_OK, radiant_channel_rf_freq_get(0u, &a));
	/* ANT's power-on RF index is 66; 57 would half-work a host that never set it. */
	zassert_equal(66u, a);
	zassert_equal(RADIANT_CH_OK, radiant_channel_search_waveform_get(0u, &u16));
	zassert_equal(RADIANT_CH_SEARCH_WAVEFORM_DEFAULT, u16);
	zassert_equal(RADIANT_CH_OK, radiant_channel_sdu_mask_config_get(0u, &a));
	zassert_equal(RADIANT_CH_SDU_MASK_OFF, a);

	/* Round-trips. tools/ant_features.py checks that the advisory ones
	 * come back even where a backend merges windows and ignores them. Only
	 * the two waveform values sdk-ant names round-trip - see the header. */
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_search_waveform_set(
			      0u, RADIANT_CH_SEARCH_WAVEFORM_FAST));
	zassert_equal(RADIANT_CH_OK, radiant_channel_search_waveform_get(0u, &u16));
	zassert_equal(RADIANT_CH_SEARCH_WAVEFORM_FAST, u16);

	zassert_equal(RADIANT_CH_OK, radiant_channel_sharing_cycles_set(0u, 7u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_sharing_cycles_get(0u, &a));
	zassert_equal(7u, a);

	/* Proximity round-trips; `custom` is written only with the custom
	 * threshold (0x80), so a bin leaves the last custom value alone. */
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_prox_search_set(
			      0u, RADIANT_CH_PROX_THRESHOLD_CUSTOM, 0x41u, true));
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_search_set(0u, 7u, 0x9Bu, true));
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_search_get(0u, &a, &b));
	zassert_equal(7u, a);
	zassert_equal(0x41u, b);
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_search_set(0u, 0u, 0u, true));

	/* Any non-zero priority normalises to 1: the contract documents 0 and
	 * 1 and permits no INVALID_PARAMETER_PROVIDED here, so a 2 cannot be
	 * refused with a code this call never returns. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_search_priority_set(0u, 2u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_search_priority_get(0u, &a));
	zassert_equal(1u, a);

	zassert_equal(RADIANT_CH_OK, radiant_channel_tx_power_set(0u, 0x80u, 0x33u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_tx_power_get(0u, &a, &b));
	zassert_equal(0x80u, a);
	zassert_equal(0x33u, b);

	zassert_equal(RADIANT_CH_OK, radiant_channel_freq_hop_table_set(0u, 3u, 39u, 57u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_freq_hop_table_get(0u, table));
	zassert_equal(3u, table[0]);
	zassert_equal(39u, table[1]);
	zassert_equal(57u, table[2]);

	zassert_equal(RADIANT_CH_OK, radiant_channel_sdu_mask_config_set(0u, 0x81u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_sdu_mask_config_get(0u, &a));
	zassert_equal(0x81u, a);

	/*
	 * Assigning resets the configuration. A channel reassigned to a
	 * different type must not inherit the last session's ID, or a host
	 * that opens without setting one silently tracks the previous sensor
	 * instead of being told RADIANT_CH_ERR_ID_NOT_SET.
	 */
	zassert_equal(RADIANT_CH_OK, radiant_channel_unassign(0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(0u, TYPE_MASTER, 1u, 0u));
	zassert_equal(RADIANT_CH_ERR_ID_NOT_SET, radiant_channel_open(0u, 0u, radiant_radio_now()));
	zassert_equal(RADIANT_CH_OK, radiant_channel_search_waveform_get(0u, &u16));
	zassert_equal(RADIANT_CH_SEARCH_WAVEFORM_DEFAULT, u16);

	radio_clean();
}

ZTEST(radiant_channel, test_status_byte_carries_type_network_and_state)
{
	static const uint8_t types[] = {
		TYPE_SLAVE,          TYPE_MASTER,         TYPE_SHARED_SLAVE,
		TYPE_SHARED_MASTER,  TYPE_SLAVE_RX_ONLY,  TYPE_MASTER_TX_ONLY
	};
	radiant_time_t t0;
	uint8_t status = 0u;
	uint8_t i;

	RADIANT_TEST_FULL_TABLE();

	up();
	t0 = radiant_radio_now();

	/* Rev 5.1 section 9.5.7.1: state in bits 1:0, network in 3:2, type in
	 * 7:4. Type values already sit in the top nibble - shifting them would
	 * zero the channel type on every live master. */
	for (i = 0u; i < (uint8_t)ARRAY_SIZE(types); i++) {
		uint8_t net = (uint8_t)(i % RADIANT_CHANNEL_NETWORK_COUNT);
		bool master = (types[i] & RADIANT_CH_TYPE_MASTER_BIT) != 0u;

		zassert_equal(RADIANT_CH_OK, radiant_channel_assign(i, types[i], net, 0u));
		zassert_equal(RADIANT_CH_OK, radiant_channel_status_get(i, &status));
		zassert_equal((uint8_t)(types[i] | (uint8_t)((net & 3u) << 2) |
					RADIANT_CH_STATUS_ASSIGNED),
			      status, "0x%02x %u -> 0x%02x",
			      types[i], net, status);

		zassert_equal(RADIANT_CH_OK,
			      radiant_channel_id_set(i, TEST_DEVNUM, TEST_DEVTYPE,
						 TEST_TRANSTYPE));
		zassert_equal(RADIANT_CH_OK, radiant_channel_open(i, 0u, t0));
		zassert_equal(RADIANT_CH_OK, radiant_channel_status_get(i, &status));
		zassert_equal((uint8_t)(types[i] | (uint8_t)((net & 3u) << 2) |
					(master ? RADIANT_CH_STATUS_TRACKING
						: RADIANT_CH_STATUS_SEARCHING)),
			      status, "0x%02x -> 0x%02x", types[i],
			      status);
		zassert_equal(master, radiant_channel_is_master(i), "type 0x%02x", types[i]);

		zassert_equal(RADIANT_CH_OK, radiant_channel_close(i, t0));
	}

	radio_clean();
}

/* Eight networks, two status bits (Rev 5.1 9.5.7.1): the field carries the
 * network mod 4, so network 5 reads as 1 and nothing spills into the type
 * nibble. Any eight-network device aliases the same way. */
ZTEST(radiant_channel, test_status_byte_aliases_networks_above_three)
{
	uint8_t status = 0u;

	up();
	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(0u, TYPE_SLAVE, 5u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_status_get(0u, &status));
	zassert_equal(0x04u, status & RADIANT_CH_STATUS_NETWORK_MASK,
		      "network 5 -> bits 01, got 0x%02x", status);
	zassert_equal((uint8_t)(TYPE_SLAVE | 0x04u | RADIANT_CH_STATUS_ASSIGNED), status);

	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(1u, TYPE_MASTER, 7u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_status_get(1u, &status));
	zassert_equal((uint8_t)(TYPE_MASTER | 0x0Cu | RADIANT_CH_STATUS_ASSIGNED), status,
		      "network 7 -> bits 11, got 0x%02x", status);
	zassert_equal(7u, radiant_channel_network_get(1u));

	radio_clean();
}

ZTEST(radiant_channel, test_an_unrecognised_channel_type_is_accepted)
{
	uint8_t status = 0u;

	/* radiant_ant_channel_assign()'s permitted error set has no code left to reject
	 * a channel type with (INVALID_MESSAGE is already spoken for by the
	 * channel number, and INVALID_PARAMETER_PROVIDED is not in the set). So
	 * the type's top nibble is carried as given, only bit 4 interpreted. */
	up();
	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(0u, 0x70u, 0u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_status_get(0u, &status));
	zassert_equal((uint8_t)(0x70u | RADIANT_CH_STATUS_ASSIGNED), status);
	zassert_true(radiant_channel_is_master(0u));

	radio_clean();
}

/* ...but its low nibble is dropped there (security review 2026-11-22,
 * Hardening). The status byte never carried it, and the adapter compared the
 * stored byte both masked and raw, so 0x41 read back as SLAVE_RX_ONLY while
 * acknowledging like a bidirectional slave. Normalised once, every reader of
 * radiant_channel_type_get() sees the type the host is told it has. */
ZTEST(radiant_channel, test_the_low_nibble_of_the_channel_type_is_dropped)
{
	static const uint8_t in[] = { 0x41u, 0x5Fu, 0x01u, 0x7Fu };
	static const uint8_t out[] = { 0x40u, 0x50u, 0x00u, 0x70u };
	uint8_t status = 0u;

	up();
	for (uint8_t i = 0u; i < ARRAY_SIZE(in); i++) {
		zassert_equal(RADIANT_CH_OK, radiant_channel_assign(0u, in[i], 0u, 0u));
		zassert_equal(out[i], radiant_channel_type_get(0u),
			      "type 0x%02x stored as 0x%02x", in[i],
			      radiant_channel_type_get(0u));
		zassert_equal(RADIANT_CH_OK, radiant_channel_status_get(0u, &status));
		zassert_equal((uint8_t)(out[i] | RADIANT_CH_STATUS_ASSIGNED), status);
		zassert_equal(RADIANT_CH_OK, radiant_channel_unassign(0u));
	}

	radio_clean();
}

/* ---------------------------------------------------------------------------
 * A receiver at a fraction of its master's rate
 *
 * The heart-rate profile lets a receiver open at 16140 or 32280 against a
 * strap sending at 8070, and hear every 2nd or 4th message. The receiver's own
 * period is what drifts, so it can be 50 or 99 us off after one slot where a
 * full-rate one is 25.
 * ---------------------------------------------------------------------------
 */

/* The instant of the master's message `n`, when its clock and ours differ by
 * `ppm` together. */
static radiant_time_t strap_at(radiant_time_t t0, uint32_t n, int32_t ppm)
{
	return t0 + ((radiant_time_t)n * 8070u * (radiant_time_t)(1000000 + ppm)) / 32768u;
}

/* Is the master's message `n` inside the window this channel would open? */
static void assert_covered(uint8_t ch, radiant_time_t t, uint32_t every, int32_t ppm,
			   uint32_t gone, const char *what)
{
	radiant_time_t predicted = radiant_channel_next_slot(ch);
	uint32_t err = (uint32_t)((t > predicted) ? (t - predicted) : (predicted - t));

	zassert_true(err <= radiant_channel_guard_us(ch),
		     "%ux, %d ppm, %u %s: %u us off, guard %u", every, ppm, gone, what, err,
		     radiant_channel_guard_us(ch));
}

ZTEST(radiant_channel, test_a_receiver_at_a_fraction_of_the_rate_holds_its_master)
{
	static const uint32_t every[] = { 1u, 2u, 4u };
	/* +/-50 ppm at each end, in all three combinations, and an ordinary crystal. */
	static const int32_t ppm[] = { 100, -100, 0, 20 };
	radiant_time_t t0;

	up();
	t0 = radiant_radio_now();

	for (uint32_t e = 0u; e < ARRAY_SIZE(every); e++) {
		for (uint32_t p = 0u; p < ARRAY_SIZE(ppm); p++) {
			struct radiant_channel_id id = { TEST_DEVNUM, 0x78u, 1u };
			uint32_t n = 0u;

			assign_and_id(1u, TYPE_SLAVE);
			zassert_equal(RADIANT_CH_OK,
				      radiant_channel_period_set(1u, (uint16_t)(8070u * every[e])));
			zassert_equal(RADIANT_CH_OK, radiant_channel_open(1u, 0u, t0));
			radiant_channel_on_acquired(1u, &id, strap_at(t0, 0u, ppm[p]));

			/* Twice: straight after acquisition, with nothing measured
			 * yet, and with the estimator settled. */
			for (uint32_t pass = 0u; pass < 2u; pass++) {
				/* The longest run of losses first, then every other one. */
				for (uint32_t lost = RADIANT_CHANNEL_RX_FAIL_TO_SEARCH;
				     lost-- > 0u;) {
					for (uint32_t i = 0u; i < lost; i++) {
						n += every[e];
						zassert_false(radiant_channel_on_slot_missed(
							1u, strap_at(t0, n, ppm[p])));
					}
					n += every[e];
					assert_covered(1u, strap_at(t0, n, ppm[p]), every[e],
						       ppm[p], lost, "lost");
					radiant_channel_on_slot(1u, strap_at(t0, n, ppm[p]));
				}
				/* The longest run without the radio (another stack). */
				for (uint32_t i = 1u; i < RADIANT_CHANNEL_DENY_TO_SEARCH; i++) {
					n += every[e];
					zassert_false(radiant_channel_on_slot_denied(
						1u, strap_at(t0, n, ppm[p])));
				}
				n += every[e];
				assert_covered(1u, strap_at(t0, n, ppm[p]), every[e], ppm[p],
					       RADIANT_CHANNEL_DENY_TO_SEARCH - 1u, "denied");
				radiant_channel_on_slot(1u, strap_at(t0, n, ppm[p]));

				for (uint32_t i = 0u; i < 64u; i++) {
					n += every[e];
					/* While nothing is lost the window is no wider
					 * than a full-rate receiver's may be. */
					zassert_true(radiant_channel_guard_us(1u) <=
						     RADIANT_CHANNEL_GUARD_MAX_US);
					assert_covered(1u, strap_at(t0, n, ppm[p]), every[e],
						       ppm[p], 0u, "lost");
					radiant_channel_on_slot(1u, strap_at(t0, n, ppm[p]));
				}
			}
			zassert_equal(0u, n_evts, "it never went back to search");
			zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, t0));
			zassert_equal(RADIANT_CH_OK, radiant_channel_unassign(1u));
			n_evts = 0u;
		}
	}
	radio_clean();
}

/* Misses are counted in the receiver's own periods, so a strap that leaves is
 * noticed 2 or 4 times later; the search time is in seconds and does not
 * stretch. */
ZTEST(radiant_channel, test_a_receiver_at_a_fraction_of_the_rate_gives_up_in_its_own_periods)
{
	static const uint16_t period[] = { 8070u, 16140u, 32280u };
	struct radiant_channel_id id = { TEST_DEVNUM, 0x78u, 1u };
	radiant_time_t t0;

	up();
	t0 = radiant_radio_now();

	for (uint32_t k = 0u; k < ARRAY_SIZE(period); k++) {
		radiant_time_t p = radiant_channel_counts_to_us(period[k]);
		radiant_time_t gone;

		n_evts = 0u;
		assign_and_id(1u, TYPE_SLAVE);
		zassert_equal(RADIANT_CH_OK, radiant_channel_period_set(1u, period[k]));
		zassert_equal(RADIANT_CH_OK, radiant_channel_search_timeout_set(1u, 4u));
		zassert_equal(RADIANT_CH_OK, radiant_channel_open(1u, 0u, t0));
		zassert_equal(t0 + 10000000u, radiant_channel_search_deadline(1u));
		radiant_channel_on_acquired(1u, &id, t0);

		for (uint32_t i = 1u; i < RADIANT_CHANNEL_RX_FAIL_TO_SEARCH; i++) {
			zassert_equal(t0 + i * p, radiant_channel_next_slot(1u));
			zassert_false(radiant_channel_on_slot_missed(1u, t0 + i * p));
		}
		zassert_true(radiant_channel_on_slot_missed(1u, t0 + 8u * p));
		zassert_equal(1u, evt_count_of(1u, RADIANT_CH_EVENT_RX_FAIL_GO_TO_SEARCH));

		/* The search starts one period after the last slot missed. */
		gone = t0 + 9u * p;
		zassert_equal(gone + 10000000u, radiant_channel_search_deadline(1u));
		zassert_equal(0u, radiant_channel_tick(gone + 9999999u));
		zassert_equal(1u, radiant_channel_tick(gone + 10000000u));
		zassert_equal(1u, evt_count_of(1u, RADIANT_CH_EVENT_RX_SEARCH_TIMEOUT));
		zassert_equal(RADIANT_CH_OK, radiant_channel_unassign(1u));
	}
	radio_clean();
}

/* An inbound burst longer than a period: the owner steps the slot clock over
 * the periods it spent on the burst (radiant_channel_catch_up()). The master
 * kept transmitting, so that is no miss - but nothing re-synced through those
 * periods, so the guard must widen by one drift quantum per period stepped
 * over, and come straight back once a slot is heard. Without it the first
 * window after a long burst was the narrow one, sized for a single period of
 * drift. */
ZTEST(radiant_channel, test_guard_widens_for_periods_a_burst_stepped_over)
{
	radiant_time_t t0;
	radiant_time_t next;
	radiant_time_t period;
	uint32_t narrow;
	uint32_t resid;
	uint8_t i;

	up();
	t0 = radiant_radio_now();
	acquire_slave(1u, t0);
	(void)clean_slots(1u, 64u, 3);

	next = clean_slots(1u, 1u, 3);
	period = radiant_channel_next_slot(1u) - next;
	next = radiant_channel_next_slot(1u);
	narrow = radiant_channel_guard_us(1u);
	resid = radiant_channel_residual_us(1u);

	/* A burst that ran three periods past the next slot. */
	radiant_channel_catch_up(1u, next + 2u * period + 1u);
	zassert_equal(next + 3u * period, radiant_channel_next_slot(1u));
	zassert_equal(narrow + 3u * RADIANT_CHANNEL_DRIFT_WORST_US,
		      radiant_channel_guard_us(1u),
		      "guard %u from %u",
		      radiant_channel_guard_us(1u), narrow);
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u));

	/* The slot after them is heard, but it was predicted across the
	 * stepped-over periods, so it must not feed the clock estimator - a
	 * 40 us error here is our extrapolation, not the master's clock. */
	(void)clean_slots(1u, 1u, 40);
	zassert_equal(resid, radiant_channel_residual_us(1u));
	zassert_equal(narrow, radiant_channel_guard_us(1u));

	/* Never search evidence: after another long burst the full RX_FAIL
	 * budget is still there - seven misses stay TRACKING, as without it. */
	next = radiant_channel_next_slot(1u);
	radiant_channel_catch_up(1u, next + 20u * period);
	for (i = 1u; i < RADIANT_CHANNEL_RX_FAIL_TO_SEARCH; i++) {
		zassert_false(radiant_channel_on_slot_missed(1u, radiant_radio_now()),
			      "miss %u", i);
	}
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	radio_clean();
}

/* A window that heard the master only on a frame it must not re-anchor on (a
 * reply, an ACK, an in-slot burst packet) still proves the master is there:
 * radiant_channel_on_heard_unanchored() retires the misses before it, as a
 * heard slot did before the opener gate, so misses either side of it do not
 * add up to RX_FAIL_GO_TO_SEARCH. Nothing re-anchored, so the guard stays as
 * wide as those misses made it. */
ZTEST(radiant_channel, test_heard_unanchored_window_retires_misses_not_guard)
{
	radiant_time_t t0;
	radiant_time_t next;
	radiant_time_t period;
	uint32_t narrow;
	uint32_t wide;
	uint8_t i;

	up();
	t0 = radiant_radio_now();
	acquire_slave(1u, t0);
	(void)clean_slots(1u, 64u, 3);

	next = clean_slots(1u, 1u, 3);
	period = radiant_channel_next_slot(1u) - next;
	narrow = radiant_channel_guard_us(1u);

	/* One short of the RX_FAIL budget. */
	for (i = 1u; i < RADIANT_CHANNEL_RX_FAIL_TO_SEARCH; i++) {
		zassert_false(radiant_channel_on_slot_missed(1u, radiant_radio_now()),
			      "miss %u", i);
	}
	wide = radiant_channel_guard_us(1u);

	/* The next window hears only an ACK: one period stepped, no anchor. */
	next = radiant_channel_next_slot(1u);
	radiant_channel_on_heard_unanchored(1u, next + wide + 1u);
	zassert_equal(next + period, radiant_channel_next_slot(1u),
		      "not stepped one period on the master's phase");
	zassert_equal(wide + RADIANT_CHANNEL_DRIFT_WORST_US,
		      radiant_channel_guard_us(1u),
		      "guard %u from %u: the retired misses must still widen it",
		      radiant_channel_guard_us(1u), wide);

	/* The full budget is back: seven more misses stay TRACKING. Before,
	 * the first of them was the eighth in a row and went to search. */
	for (i = 1u; i < RADIANT_CHANNEL_RX_FAIL_TO_SEARCH; i++) {
		zassert_false(radiant_channel_on_slot_missed(1u, radiant_radio_now()),
			      "miss %u after a heard window", i);
	}
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u));

	/* A slot heard on an opener re-anchors and narrows it back. */
	(void)clean_slots(1u, 1u, 3);
	zassert_equal(narrow, radiant_channel_guard_us(1u));

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(1u, radiant_radio_now()));
	radio_clean();
}

/* ---------------------------------------------------------------------------
 * Proximity search (0x71)
 * ---------------------------------------------------------------------------
 */

ZTEST(radiant_channel, test_prox_search_accepts_every_bin_and_maps_it_to_dbm)
{
	/* Nordic's approximate nRF51 levels (radiant_channel.c): bin 1 is
	 * -44 dBm, 4 dB a bin, bin 10 is -80. Monotonic: a higher bin is a
	 * weaker floor, i.e. farther away. */
	static const int8_t want[11] = {
		0, -44, -48, -52, -56, -60, -64, -68, -72, -76, -80,
	};
	uint8_t t = 0u;
	uint8_t c = 0u;
	int8_t dbm = 1;

	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(0u, TYPE_SLAVE, 0u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_min_rssi(0u, &dbm));
	zassert_equal(0, dbm, "off by default");

	for (uint8_t bin = 0u; bin <= RADIANT_CH_PROX_THRESHOLD_MAX; bin++) {
		zassert_equal(RADIANT_CH_OK,
			      radiant_channel_prox_search_set(0u, bin, 0u, true),
			      "bin %u", bin);
		zassert_equal(RADIANT_CH_OK, radiant_channel_prox_search_get(0u, &t, &c));
		zassert_equal(bin, t);
		zassert_equal(RADIANT_CH_OK, radiant_channel_prox_min_rssi(0u, &dbm));
		zassert_equal(want[bin], dbm, "bin %u: %d dBm", bin, dbm);
	}
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM, radiant_channel_prox_min_rssi(0u, NULL));
	zassert_equal(RADIANT_CH_OK, radiant_channel_unassign(0u));
}

ZTEST(radiant_channel, test_prox_search_refuses_eleven_and_the_unused_range)
{
	uint8_t t = 0xEEu;
	uint8_t c = 0u;

	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(0u, TYPE_SLAVE, 0u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_search_set(0u, 5u, 0u, true));

	/* 11..0x7F and 0x81..0xFF: refused, and the 5 in force is kept. */
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM,
		      radiant_channel_prox_search_set(0u, 11u, 0u, true));
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM,
		      radiant_channel_prox_search_set(0u, 0x7Fu, 0u, true));
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM,
		      radiant_channel_prox_search_set(0u, 0x81u, 60u, true));
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM,
		      radiant_channel_prox_search_set(0u, 0xFFu, 60u, true));
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_search_get(0u, &t, &c));
	zassert_equal(5u, t);

	/* An unassigned channel is WRONG_STATE, as every setter here. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_unassign(0u));
	zassert_equal(RADIANT_CH_ERR_WRONG_STATE,
		      radiant_channel_prox_search_set(0u, 1u, 0u, true));
}

ZTEST(radiant_channel, test_prox_search_custom_threshold_is_a_magnitude)
{
	uint8_t t = 0u;
	uint8_t c = 0u;
	int8_t dbm = 0;

	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(0u, TYPE_SLAVE, 0u, 0u));

	/* [inferred] custom 60 is -60 dBm. */
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_prox_search_set(
			      0u, RADIANT_CH_PROX_THRESHOLD_CUSTOM, 60u, true));
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_min_rssi(0u, &dbm));
	zassert_equal(-60, dbm);
	zassert_equal(RADIANT_CH_OK,
		      radiant_channel_prox_search_set(
			      0u, RADIANT_CH_PROX_THRESHOLD_CUSTOM,
			      RADIANT_CH_PROX_CUSTOM_MAX, true));
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_min_rssi(0u, &dbm));
	zassert_equal(-127, dbm);

	/* 0 and past 127 are refused, and leave the threshold as it was. */
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM,
		      radiant_channel_prox_search_set(
			      0u, RADIANT_CH_PROX_THRESHOLD_CUSTOM, 0u, true));
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM,
		      radiant_channel_prox_search_set(
			      0u, RADIANT_CH_PROX_THRESHOLD_CUSTOM, 128u, true));
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_search_get(0u, &t, &c));
	zassert_equal(RADIANT_CH_PROX_THRESHOLD_CUSTOM, t);
	zassert_equal(RADIANT_CH_PROX_CUSTOM_MAX, c);

	zassert_equal(RADIANT_CH_OK, radiant_channel_unassign(0u));
}

ZTEST(radiant_channel, test_prox_search_refused_without_rssi)
{
	uint8_t t = 0xEEu;
	uint8_t c = 0u;

	zassert_equal(RADIANT_CH_OK, radiant_channel_assign(0u, TYPE_SLAVE, 0u, 0u));

	/* A radio with no RSSI on its frames cannot run the gate: every
	 * non-zero threshold is refused, and off is still accepted. */
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM,
		      radiant_channel_prox_search_set(0u, 1u, 0u, false));
	zassert_equal(RADIANT_CH_ERR_INVALID_PARAM,
		      radiant_channel_prox_search_set(
			      0u, RADIANT_CH_PROX_THRESHOLD_CUSTOM, 60u, false));
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_search_set(0u, 0u, 0u, false));
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_search_get(0u, &t, &c));
	zassert_equal(0u, t);

	zassert_equal(RADIANT_CH_OK, radiant_channel_unassign(0u));
}

ZTEST(radiant_channel, test_prox_search_is_one_shot)
{
	struct radiant_channel_id acquired = { TEST_DEVNUM, TEST_DEVTYPE,
					       TEST_TRANSTYPE };
	radiant_time_t t0;
	uint8_t t = 0xEEu;
	uint8_t c = 0u;
	int8_t dbm = 1;

	RADIANT_TEST_FULL_TABLE();

	up();
	t0 = radiant_radio_now();

	/* A search timeout keeps it (ANT MP Rev 5.1 6.4, AN12 section 4). */
	assign_and_id(4u, TYPE_SLAVE);
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_search_set(4u, 3u, 0u, true));
	zassert_equal(RADIANT_CH_OK, radiant_channel_search_timeout_set(4u, 1u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_lp_search_timeout_set(4u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(4u, 0u, t0));
	zassert_equal(1u, radiant_channel_tick(t0 + 2500000u));
	zassert_equal(RADIANT_CH_STATE_ASSIGNED, radiant_channel_state_get(4u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_search_get(4u, &t, &c));
	zassert_equal(3u, t, "a search timeout cleared the threshold");

	/* A successful acquisition clears it: the next search, after a drop
	 * or a reopen, is at any distance unless the host sets it again. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_open(4u, 0u, radiant_radio_now()));
	radiant_channel_on_acquired(4u, &acquired, radiant_radio_now());
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(4u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_search_get(4u, &t, &c));
	zassert_equal(0u, t, "the acquisition did not clear the threshold");
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_min_rssi(4u, &dbm));
	zassert_equal(0, dbm);

	zassert_equal(RADIANT_CH_OK, radiant_channel_close(4u, radiant_radio_now()));
	radio_clean();
}
