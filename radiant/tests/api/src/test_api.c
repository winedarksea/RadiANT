/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_api.c - ztest coverage for radiant_api.c's composition (previously
 * untested; the module suites below it were). Clean-room; see
 * docs/decisions.md#adr-0002.
 *
 * Two constraints:
 *   1. Never k_sleep() while a fake_radio operation is armed - ztest is
 *      cooperative and the event thread (prio 6) only runs when this thread
 *      blocks, so a sleep loses ordering control. The housekeeping-watchdog
 *      tests sleep deliberately, with the radio quiet first.
 *   2. This suite cannot reproduce H1 (the thread/interrupt race in
 *      radiant_sched.c): fake_radio delivers callbacks synchronously, so an
 *      ISR preempting thread context is unreachable here. A green run proves
 *      the logic, not the concurrency.
 */

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <string.h>

#include "fake_radio.h"

#include "radiant_ant_internal.h"
#include "radiant_ant_priv.h"
#include <radiant/radiant_channel.h>
#include <radiant/radiant_diag.h>
#include <radiant/radiant_event.h>
#include <radiant/radiant_frame.h>
#include <radiant/radiant_profile_handoff.h>
#include <radiant/radiant_sched.h>
#include <radiant/radiant_search.h>
#include <radiant/radiant_sec.h>
#include <radiant/radiant_transfer.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>

#if defined(RADIANT_TESTS_HAVE_BRIDGE)
#include "bridge_burst_bufs.h"
#endif

/* A real sensor (#14871 / 0x3A17, bicycle power, trans type 5) so byte
 * comparisons against capture lines need no translation. */
#define CH          0u
#define DEVNUM      0x3A17u
#define DEVNUM_LO   0x17u
#define DEVNUM_HI   0x3Au
#define DEVTYPE     0x0Bu
#define TRANSTYPE   5u
#define RF_INDEX    57u

/* Body layout in ANT's tracking geometry: [ttype][ctrl][d0..d7]. */
#define BODY_TTYPE  0u
#define BODY_CTRL   1u
#define BODY_D0     2u

/* An on-air frame as fake_radio stores it: address bytes then body bytes, no
 * preamble and no CRC. 5 + 10. */
#define AIR_LEN     15u

#define PERIOD_US \
	radiant_channel_counts_to_us(RADIANT_CHANNEL_PERIOD_ANT_PLUS)

/* radiant_ant_on_message() is resolved at link time; the firmware's definition is
 * apps/common/ant_serial_bridge.c, this file's records instead of serialising -
 * everything the host would see passes through here. */

#define MSGLOG_MAX 64

struct msg_rec {
	uint8_t id;
	uint8_t len;
	uint8_t blocks_released;
	uint8_t data[RADIANT_WIRE_MAX_SIZE_VALUE];
};

#if defined(RADIANT_TESTS_HAVE_BRIDGE)
/* Every message also goes through the bridge's burst-buffer ledger
 * (bridge_burst_bufs.c) while a case has this set; api_reset() clears it. */
static bool bridge_ledger_on;
#endif

static struct msg_rec msglog[MSGLOG_MAX];
static uint32_t       n_msg; /* attempted, so an overflow is visible */

/* EVENT_TX and EVENT_CHANNEL_COLLISION per channel, counted past the end of
 * msglog: a run of many periods sends more events than the log holds. Reset
 * with the log in api_reset(). */
static uint32_t ev_tx_n[RADIANT_CHANNEL_COUNT];
static uint32_t ev_coll_n[RADIANT_CHANNEL_COUNT];
/* The same for an outgoing transfer's terminals; test_burst_pair.c reads them. */
uint32_t api_ev_xfer_ok[RADIANT_CHANNEL_COUNT];
uint32_t api_ev_xfer_fail[RADIANT_CHANNEL_COUNT];

static void count_tx_and_collision(const struct radiant_ant_msg *msg)
{
	uint8_t ch;

	if (msg->id != (uint8_t)RADIANT_WIRE_MESG_RESPONSE_EVENT_ID ||
	    msg->len < 3u ||
	    msg->data[1] != (uint8_t)RADIANT_WIRE_MESG_EVENT_ID) {
		return;
	}
	ch = msg->data[0];
	if (ch >= (uint8_t)RADIANT_CHANNEL_COUNT) {
		return;
	}
	if (msg->data[2] == (uint8_t)RADIANT_WIRE_EVENT_TX) {
		ev_tx_n[ch]++;
	} else if (msg->data[2] ==
		   (uint8_t)RADIANT_WIRE_EVENT_CHANNEL_COLLISION) {
		ev_coll_n[ch]++;
	} else if (msg->data[2] == (uint8_t)RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED) {
		api_ev_xfer_ok[ch]++;
	} else if (msg->data[2] == (uint8_t)RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED) {
		api_ev_xfer_fail[ch]++;
	}
}

void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	if (msg == NULL || msg->data == NULL) {
		return;
	}
	count_tx_and_collision(msg);
#if defined(RADIANT_TESTS_HAVE_BRIDGE)
	if (bridge_ledger_on) {
		(void)bridge_burst_handover(msg);
	}
#endif
	if (n_msg < MSGLOG_MAX) {
		uint8_t n = msg->len;

		if (n > (uint8_t)sizeof(msglog[0].data)) {
			n = (uint8_t)sizeof(msglog[0].data);
		}
		msglog[n_msg].id = msg->id;
		msglog[n_msg].len = n;
		msglog[n_msg].blocks_released = msg->blocks_released;
		memcpy(msglog[n_msg].data, msg->data, n);
	}
	n_msg++;
}

/* Deliver whatever the core has queued, from this thread - keeps assertions
 * deterministic instead of sleeping for the event thread (constraint 1). */
static void drain(void)
{
	(void)radiant_event_drain(0u);
}

/* Read access for the suite's other files (test_api_sec_host.c), which see
 * the same stream; declared there. Index i < api_msglog_count(), or NULL. */
uint32_t api_msglog_count(void)
{
	return (n_msg < MSGLOG_MAX) ? n_msg : MSGLOG_MAX;
}

const uint8_t *api_msglog_get(uint32_t i, uint8_t *id, uint8_t *len)
{
	if (i >= api_msglog_count()) {
		return NULL;
	}
	*id = msglog[i].id;
	*len = msglog[i].len;
	return msglog[i].data;
}

static uint32_t count_msgs(uint8_t id)
{
	uint32_t n = 0u;
	uint32_t i;

	for (i = 0u; i < n_msg && i < MSGLOG_MAX; i++) {
		if (msglog[i].id == id) {
			n++;
		}
	}
	return n;
}

/* Host-facing BROADCAST_DATA on channel `ch` whose payload page byte is
 * `page`. Not static: test_api_sec.c joins this suite and asks what reached
 * the host. */
uint32_t api_test_count_bcast(uint8_t ch, uint8_t page);

uint32_t api_test_count_bcast(uint8_t ch, uint8_t page)
{
	uint32_t n = 0u;
	uint32_t i;

	(void)radiant_event_drain(0u);
	for (i = 0u; i < n_msg && i < MSGLOG_MAX; i++) {
		if (msglog[i].id == (uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID &&
		    msglog[i].len >= 2u && msglog[i].data[0] == ch &&
		    msglog[i].data[1] == page) {
			n++;
		}
	}
	return n;
}

/* Unsolicited channel events, by code. MESG_RESPONSE_EVENT_ID carries both
 * command replies and channel events; byte 1 == MESG_EVENT_ID distinguishes
 * the two, else a "none raised" assertion would pass for the wrong reason. */
static uint32_t count_channel_events(uint8_t ch, uint8_t code)
{
	uint32_t n = 0u;
	uint32_t i;

	for (i = 0u; i < n_msg && i < MSGLOG_MAX; i++) {
		if (msglog[i].id != (uint8_t)RADIANT_WIRE_MESG_RESPONSE_EVENT_ID ||
		    msglog[i].len < 3u) {
			continue;
		}
		if (msglog[i].data[0] == ch &&
		    msglog[i].data[1] == (uint8_t)RADIANT_WIRE_MESG_EVENT_ID &&
		    msglog[i].data[2] == code) {
			n++;
		}
	}
	return n;
}

static int index_of_channel_event(uint8_t ch, uint8_t code);

/* ---------------------------------------------------------------------------
 * Fixture
 * ---------------------------------------------------------------------------
 */

static const uint8_t ant_plus_key[8] = {
	0xB9u, 0xA5u, 0x21u, 0xFBu, 0xBDu, 0x72u, 0xC3u, 0x45u
};

/* What the host writes into the channel's broadcast buffer, and therefore what
 * every acknowledgement this master sends must carry. */
static const uint8_t bcast_payload[8] = {
	0x10u, 0xBDu, 0xFFu, 0x50u, 0xDEu, 0x11u, 0x64u, 0x00u
};

/* The slave's payload, from the capture: C0 xx 5A A5 00 11 22 33. */
static const uint8_t peer_payload[8] = {
	0xC0u, 0x00u, 0x5Au, 0xA5u, 0x00u, 0x11u, 0x22u, 0x33u
};

static void *api_setup(void)
{
	fake_radio_reset();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_init(),
		      "radiant_ant_init() failed");
	return NULL;
}

/*
 * radiant_ant_init() creates a thread and must run once for the suite; per-test
 * reset is radiant_ant_stack_reset() plus a fresh mock. k_sched_lock() guards the
 * mock reset because fake_radio_reset() puts the HAL back to pre-init, and
 * the event thread calling radiant_radio_now() in that window would be
 * asking a radio that doesn't exist.
 */
/* Channel type open_background_scan_channel() assigns; reset per test. */
static uint8_t bg_scan_type;

/* A fresh stack on a fresh mock. long_match: the nRF preset without the
 * ADR 0022 wildcard (api_long_match()). The test's preset is applied before
 * the stack reset too, on both paths, because radiant_ant_stack_reset() runs
 * radiant_search_init(), which reads the caps then and keeps them: without
 * it the stack saw whatever caps the previous test left. */
static void api_reset(bool long_match)
{
	bg_scan_type = (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY;
#if defined(CONFIG_RADIANT_DIAG_COUNTERS)
	radiant_diag_core_reset();
#endif
	k_sched_lock();
	if (long_match) {
		fake_radio_caps_preset_nrf_long_match();
	} else {
		fake_radio_caps_preset_nrf();
	}
	k_sched_unlock();
	(void)radiant_ant_stack_reset();

	k_sched_lock();
	fake_radio_reset();
	if (long_match) {
		fake_radio_caps_preset_nrf_long_match();
	}
	(void)radiant_radio_init(radiant_sched_radio_cbs(), NULL);
	(void)radiant_radio_enable();
	k_sched_unlock();

	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;
	memset(ev_tx_n, 0, sizeof(ev_tx_n));
	memset(ev_coll_n, 0, sizeof(ev_coll_n));
#if defined(RADIANT_TESTS_HAVE_BRIDGE)
	bridge_ledger_on = false;
	bridge_burst_reset();
#endif
}

static void api_before(void *f)
{
	ARG_UNUSED(f);
	api_reset(false);
}

/* The whole-suite form of the api_lock rule (TODO security item 8) is the
 * assertion itself: in a build with CONFIG_ASSERT (radiant.api.sec and the
 * ASSERT run of sec_host) any radiant_sec call without the lock halts the
 * image, in any test and on the event thread. Not an after() hook: a failing
 * after() makes ztest SKIP every test behind it and still report the suite as
 * passed, which is a worse signal than the halt. */
ZTEST_SUITE(api, NULL, api_setup, api_before, NULL, NULL);

/*
 * The nRF preset ships the ADR 0022 wildcard (backend drift item 7 step 4),
 * so a search window is one wild_last filter. The cases that call this read
 * device numbers off the armed sweep set (armed_search_window(), the 32-set
 * shape: eight filters, devnum_lo in addr[2]), so they run on the long-match
 * preset; the rest of the suite runs on the shipping short match. First thing
 * in a case: it resets the stack again, as api_before() did.
 */
static void api_long_match(void)
{
	api_reset(true);
}

/* Close the channel first: a live channel keeps the radio armed forever
 * (correct behaviour), which would make an unconditional is_idle() a false
 * alarm. */
static void end_of_test(void)
{
	(void)radiant_ant_channel_close(CH);
	fake_radio_advance(1000u);
	drain();

	zassert_true(fake_radio_is_idle(), "radio not idle: %s",
		     fake_radio_busy_reason());
	zassert_equal(0u, fake_radio_viol_count(), "contract violation: %s",
		      fake_radio_viol_name(fake_radio_viol(0)->code));
	zassert_true(n_msg <= MSGLOG_MAX, "the message log overflowed");
}

/* fake_radio_viol_count() == 0 without end_of_test()'s close and idle check:
 * the end of every api case that does not call end_of_test(), the sec files'
 * included (they share this suite and its api_reset(), which clears the
 * fake). Not an after() hook: on this Zephyr a zassert in after() cannot fail
 * the case (ztest passes it and skips every case behind it). */
void api_assert_no_viol(void)
{
	zassert_equal(0u, fake_radio_viol_count(), "contract violation: %s (%s)",
		      fake_radio_viol_name(fake_radio_viol(0)->code),
		      fake_radio_viol(0)->detail);
}

/* ---------------------------------------------------------------------------
 * Driving a master channel
 * ---------------------------------------------------------------------------
 */

static const struct fake_radio_arm *last_arm_of(enum fake_radio_arm_kind kind)
{
	uint32_t n = fake_radio_arm_count();

	while (n > 0u) {
		const struct fake_radio_arm *a = fake_radio_arm(--n);

		if (a == NULL || a->kind != kind || a->rc != RADIANT_RADIO_OK_RC) {
			continue;
		}
		return a;
	}
	return NULL;
}

/* Last accepted transmit with this control byte (0x0A = broadcast, 0xF2 =
 * acknowledgement) - distinguishes the two in the arm log. */
static const struct fake_radio_arm *last_tx_with_ctrl(uint8_t ctrl)
{
	uint32_t n = fake_radio_arm_count();

	while (n > 0u) {
		const struct fake_radio_arm *a = fake_radio_arm(--n);

		if (a == NULL || a->kind != FAKE_RADIO_ARM_TX ||
		    a->rc != RADIANT_RADIO_OK_RC) {
			continue;
		}
		if (a->body[BODY_CTRL] == ctrl) {
			return a;
		}
	}
	return NULL;
}

static uint32_t count_tx_with_ctrl(uint8_t ctrl)
{
	uint32_t n = fake_radio_arm_count();
	uint32_t found = 0u;
	uint32_t i;

	for (i = 0u; i < n; i++) {
		const struct fake_radio_arm *a = fake_radio_arm(i);

		/* Not one that a later write replaced before it ran. */
		if (a == NULL || a->kind != FAKE_RADIO_ARM_TX ||
		    a->rc != RADIANT_RADIO_OK_RC ||
		    (a->terminated && a->terminal_status == RADIANT_RADIO_STATUS_ABORTED)) {
			continue;
		}
		if (a->body[BODY_CTRL] == ctrl) {
			found++;
		}
	}
	return found;
}

/*
 * The peer's frame, hand-assembled rather than run through the encoder under
 * test (else the test would just assert the module agrees with itself).
 * Layout from docs/ant-radio-link.md:
 *     A6 C5 | dl dh | dtype | ttype | ctrl | d0..d7
 */
static uint8_t build_peer_frame(uint8_t *out, uint8_t ctrl, const uint8_t *payload8)
{
	out[0] = RADIANT_NET_ADDR_ANT_PLUS_0;
	out[1] = RADIANT_NET_ADDR_ANT_PLUS_1;
	out[2] = DEVNUM_LO;
	out[3] = DEVNUM_HI;
	out[4] = DEVTYPE;
	out[5] = (uint8_t)TRANSTYPE;
	out[6] = ctrl;
	memcpy(&out[7], payload8, 8u);
	return AIR_LEN;
}

/*
 * Zwift sets three network keys at startup and cycles channel 0 across
 * networks 0, 1 and 2 every ~4-5 s. Since ADR 0029 all three keys are
 * accepted (1 and 2 get RadiANT-native addresses); before it, only the ANT+
 * key was, and networks 1 and 2 never got an address.
 *
 * This test used to pin the OPPOSITE contract - that such an assign is refused
 * with RADIANT_WIRE_INVALID_NETWORK_NUMBER - and a live capture of real Zwift proved
 * that refusal to be the more serious bug
 * (captures/zwift-20260818-144612.pcap): Zwift has no recovery path for a
 * failed assign, so it spun on CLOSE_CHANNEL 5385 times over the remaining 127
 * seconds, never rebuilt its scan channel, and discovered exactly one ANT+
 * device for the whole session. See the long comment in radiant_ant_channel_assign().
 *
 * So the contract is now: WARN, and accept. The refusal must not come back
 * without a host that can survive it, which is what this test exists to stop.
 */
ZTEST(api, test_an_assign_to_a_network_with_no_key_is_accepted)
{
	/* Any key that is not the published ANT+ one: since ADR 0029 it is
	 * accepted with a RadiANT-native address. */
	static const uint8_t other_key[8] = {
		0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88
	};

	/* Network 1: no key ever installed. Accepted anyway - a background
	 * scan assigned here still works, because the sweep matches on
	 * network 0's address regardless of the channel's network number. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,1u, 0u),
		      "refusing this assign stops Zwift rebuilding its scan "
		      "channel and costs every sensor after the first");
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_unassign(CH));

	/* Network 2: a non-ANT+ key. Accepted (ADR 0029, which inverted the
	 * refusal this line used to pin), and so is the assign after it. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(2u, other_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,2u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_unassign(CH));

	/* Network 1 again, this time with the real key. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,1u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_unassign(CH));

	/* Network 0 with NO key at all: the public network. Must still work. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,0u, 0u),
		      "network 0 is ANT's public network and has a legitimate "
		      "all-zero default - refusing it breaks conformance");
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_unassign(CH));

	/* An OUT-OF-RANGE network number is a different mistake and is still
	 * refused - by radiant_channel_assign(), not by the removed check. */
	zassert_not_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  (uint8_t)RADIANT_CHANNEL_NETWORK_COUNT, 0u),
		      "an out-of-range network number must still be refused");

	api_assert_no_viol();
}

/* The highest network takes a key and an assign; one past it is a
 * network-number error on both, not a parameter error. */
ZTEST(api, test_network_seven_works_and_eight_is_out_of_range)
{
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(7u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 7u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_unassign(CH));

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_NETWORK_NUMBER,
		      radiant_ant_network_address_set(8u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_NETWORK_NUMBER,
		      radiant_ant_channel_assign(CH, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 8u, 0u));

	api_assert_no_viol();
}

/*
 * radiant_ant_channel_ext_assign_set() (0x5B on a configured channel 0) takes an
 * assigned, closed channel only, as unassign does: the byte picks the open's
 * search mode, so a channel already on air or still closing keeps the one it
 * opened with.
 */
ZTEST(api, test_ext_assign_set_needs_an_assigned_closed_channel)
{
	const uint8_t scan = (uint8_t)RADIANT_WIRE_EXT_PARAM_ALWAYS_SEARCH;

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE,
		      radiant_ant_channel_ext_assign_set(
			      (uint8_t)RADIANT_CHANNEL_COUNT, scan),
		      "a channel out of range was accepted");
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE,
		      radiant_ant_channel_ext_assign_set(CH, scan),
		      "an unassigned channel was accepted");

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal(0u, radiant_channel_ext_assign_get(CH));

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(CH));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE,
		      radiant_ant_channel_ext_assign_set(CH, scan),
		      "an open channel was accepted");

	zassert_equal(0u, radiant_channel_ext_assign_get(CH),
		      "a refused call changed the byte");

	/* A searching channel's close completes at once (the sweep chunk is
	 * not bound to it); the CLOSING refusal is in test_channel.c's
	 * test_close_with_an_operation_in_flight. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_close(CH));
	fake_radio_advance(1000u);
	drain();
	zassert_equal(RADIANT_CH_STATE_ASSIGNED, radiant_channel_state_get(CH),
		      "setup: the close did not complete");
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_ext_assign_set(CH, scan));
	zassert_equal(scan, radiant_channel_ext_assign_get(CH));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_ext_assign_set(CH, 0u),
		      "the byte cannot be cleared again");
	zassert_equal(0u, radiant_channel_ext_assign_get(CH));

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_unassign(CH));

	api_assert_no_viol();
}

/*
 * The bridge's 0x5B on an assigned channel 0 changes only the extended byte
 * in place (radiant_ant_channel_ext_assign_set()). A host that assigned channel 0 and
 * never sent 0x51 has no ID set, and the open refuses that. The old reassign
 * path always ended in radiant_ant_channel_id_set(), so the bridge re-applies the ID
 * it reads back. This is the recipe it uses; the bridge's dispatch itself is
 * compiled out of ztest (ANT_BRIDGE_PARSER_ONLY).
 */
ZTEST(api, test_an_in_place_scan_on_an_id_less_channel_opens_as_a_wildcard)
{
	const uint8_t scan = (uint8_t)RADIANT_WIRE_EXT_PARAM_ALWAYS_SEARCH;
	uint16_t      dev = 0xFFFFu;
	uint8_t       dtype = 0xFFu;
	uint8_t       ttype = 0xFFu;

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_ext_assign_set(CH, scan));

	/* (a) The contract that makes the bridge's step necessary. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_CHANNEL_ID_NOT_SET, radiant_ant_channel_open(CH),
		      "an ID-less channel opened; the bridge's ID re-apply is "
		      "no longer needed and this test should be revisited");

	/* (b) The bridge's recipe: read the ID back, set it again. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_get(CH, &dev, &dtype, &ttype));
	zassert_equal(0u, dev, "a never-set ID must read back as the wildcard");
	zassert_equal(0u, dtype);
	zassert_equal(0u, ttype);
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, dev, dtype, ttype));
	zassert_equal(scan, radiant_channel_ext_assign_get(CH),
		      "setting the ID cleared the extended byte");

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(CH));
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH));
	zassert_equal(scan, radiant_channel_ext_assign_get(CH),
		      "the scan opened without its always-search byte");

	api_assert_no_viol();
}

/* Open one channel of `type`, configured as the bench's own sensor. */
static void open_channel(uint8_t type)
{
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH, type, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, DEVNUM, DEVTYPE, TRANSTYPE));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH,
					      RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_open(CH));
}

/* What a real host does on EVENT_TX: write the next payload. This also pumps
 * a scheduling pass in thread context - the half of H1's collision the mock
 * can model. */
static void host_writes_broadcast(void)
{
	uint8_t buf[8];

	memcpy(buf, bcast_payload, sizeof(buf));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_broadcast_message_tx(CH, 8u, buf));
}

/*
 * Run the master's own slot to completion and return the t_sync it achieved.
 * Advances just past it and no further, so the turnaround the completion
 * arms is inspectable before anything is injected into it.
 */
static radiant_time_t run_one_master_slot(void)
{
	const struct fake_radio_arm *tx = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
	radiant_time_t               t_sync;

	/* Armed, not transmitted: the record is updated in place as the op
	 * runs, so `terminated` is the honest question, not a new record. */
	zassert_not_null(tx,
			 "the master's own slot was never armed: arms=%u "
			 "(tx=%u rx=%u rejected=%u etime=%u estate=%u) "
			 "pumps=%u state=%d",
			 fake_radio_arm_count(), fake_radio_stats()->arms_tx,
			 fake_radio_stats()->arms_rx,
			 fake_radio_stats()->arms_rejected,
			 fake_radio_stats()->rc_etime,
			 fake_radio_stats()->rc_estate,
			 radiant_api_stats_get()->pumps,
			 (int)radiant_channel_state_get(CH));
	zassert_false(tx->terminated,
		      "the armed slot had already run; the caller did not post "
		      "a new one: arms=%u (tx=%u rx=%u rejected=%u etime=%u "
		      "estate=%u ebusy=%u) pumps=%u dones=%u missed=%u "
		      "pending=%d state=%d now=%u last_t_sync=%u",
		      fake_radio_arm_count(), fake_radio_stats()->arms_tx,
		      fake_radio_stats()->arms_rx,
		      fake_radio_stats()->arms_rejected,
		      fake_radio_stats()->rc_etime,
		      fake_radio_stats()->rc_estate,
		      fake_radio_stats()->rc_ebusy,
		      radiant_api_stats_get()->pumps,
		      radiant_api_stats_get()->sched_dones,
		      radiant_api_stats_get()->slots_missed,
		      (int)radiant_sched_pending(CH),
		      (int)radiant_channel_state_get(CH),
		      (unsigned)radiant_radio_now(),
		      (unsigned)tx->t_sync_at);

	t_sync = tx->t_sync_at;

	/* Just past the terminal event that arms the turnaround, no further. */
	fake_radio_advance_past_tx(t_sync);
	zassert_true(tx->terminated, "the master's slot did not complete");
	return t_sync;
}

/* One whole period with nothing from the slave. The turnaround must close
 * before the next slot posts: api_pump_locked() skips a channel whose
 * scheduler slot is still pending, and between a transmit and its
 * turnaround's close the turnaround IS that slot. */
static radiant_time_t run_one_quiet_period(void)
{
	radiant_time_t t_tx;

	host_writes_broadcast();
	t_tx = run_one_master_slot();
	fake_radio_advance_past_close(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
			      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
	return t_tx;
}

/*
 * Three housekeeping passes, what k_sleep(3 * RADIANT_API_HOUSEKEEP_MS) gave
 * when the event thread woke on a fixed 50 ms tick. It now sleeps to a radio
 * deadline while nothing searches, and the fake radio clock stands still in a
 * sleep, so each pass is rung (radiant_ant_test_kick()) - the test's intent,
 * "let housekeeping run", stays what it was. Shared with the sec files.
 */
void api_housekeep_passes(void)
{
	for (int i = 0; i < 3; i++) {
		radiant_ant_test_kick();
		k_sleep(K_MSEC(RADIANT_API_HOUSEKEEP_MS));
	}
}

/*
 * Let the event thread post the next operation. A SEARCHING channel has
 * nothing host-side to pump it - a sweep's next window comes only from
 * api_housekeep(), so without this it stops dead after one window - and nor
 * does a master whose last operation was an acknowledgement. Second of the
 * two deliberate sleeps in this file (constraint 1): legitimate because
 * nothing is armed when it runs, and the assertion below checks that rather
 * than trusting it.
 */
static void run_housekeeping(void)
{
	zassert_true(fake_radio_is_idle(),
		     "sleeping with an operation armed gives the ordering away "
		     "to the event thread: %s",
		     fake_radio_busy_reason());
	api_housekeep_passes();
}

/* ---------------------------------------------------------------------------
 * The tests
 * ---------------------------------------------------------------------------
 */

/*
 * THE ONE THIS SUITE EXISTS FOR: a master must answer a slave's acknowledged
 * data with 0xF2 carrying its own broadcast buffer, 1560 us after the
 * slave's packet, on EVERY exchange - not only the first. Reference trace:
 * archive/captures/radio/2026-08-09-spike-b2-runA-burst-seq.log.
 */
ZTEST(api, test_a_master_answers_every_slave_exchange_not_only_the_first)
{
	uint8_t  frame[AIR_LEN];
	uint32_t period;
	radiant_time_t prev_slot = 0u;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);

	for (period = 0u; period < 8u; period++) {
		const struct fake_radio_arm *turn;
		const struct fake_radio_arm *reply;
		radiant_time_t               t_tx;

		host_writes_broadcast();
		t_tx = run_one_master_slot();

		/* The turnaround, armed from inside the completion of the
		 * transmit it is placed against. Measured: slave reply
		 * t_sync = master t_sync + 2190 us; guard band sized on the
		 * observed range. */
		turn = last_arm_of(FAKE_RADIO_ARM_RX);
		zassert_not_null(turn, "period %u: no turnaround was armed",
				 period);
		zassert_equal(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US -
				      CONFIG_RADIANT_MASTER_REPLY_EARLY_US,
			      turn->t_open,
			      "period %u: the turnaround did not open on the "
			      "measured edge", period);
		zassert_equal(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
				      CONFIG_RADIANT_MASTER_REPLY_LATE_US,
			      turn->t_close, "period %u: wrong close edge",
			      period);
		/*
		 * AND IT MUST RESERVE THE AIR FOR THE REPLY IT IS ABOUT TO
		 * SEND. Everything else in this test passes on a mock that owns
		 * the radio outright, which is why the missing reserve survived
		 * here for so long: on an arbitrated (MPSL) build the
		 * acknowledgement below is asked for after the granted timeslot
		 * has ended, so it never leaves, and the slave reports
		 * FAIL_NO_ACK while this suite stays green.
		 *
		 * The requirement is REPLY_US - ACK_GUARD_US + one frame's
		 * airtime measured from t_close (1560 - 250 + 150 = 1460); the
		 * assertion is >= that rather than == the constant so that
		 * retuning the tracked reserve does not fail this test for the
		 * wrong reason.
		 */
		zassert_true(turn->follow_on_us >=
				     (RADIANT_TRANSFER_REPLY_US -
				      RADIANT_TRANSFER_ACK_GUARD_US + 150u),
			     "period %u: the turnaround reserved %u us of "
			     "follow-on air, too little for the acknowledgement "
			     "it may have to transmit 1560 us after a frame "
			     "arriving at its late edge",
			     period, (unsigned)turn->follow_on_us);
		/*
		 * AND THE TRANSMIT'S RESERVE MUST COVER ALL OF IT: the
		 * turnaround is served from the transmit's grant, which an
		 * arbitrated backend allows only if the turnaround's close
		 * PLUS its own reserve fit inside it. Covering just the
		 * window lost every turnaround on MPSL, this suite green.
		 */
		{
			const struct fake_radio_arm *tx = last_arm_of(FAKE_RADIO_ARM_TX);

			zassert_not_null(tx);
			zassert_true((radiant_time_t)tx->follow_on_us >=
					     (turn->t_close - tx->t_sync_at) +
						     (radiant_time_t)turn->follow_on_us,
				     "period %u: the slot's reserve (%u us) ends before "
				     "the turnaround's (%u us past the slot)", period,
				     (unsigned)tx->follow_on_us,
				     (unsigned)((turn->t_close - tx->t_sync_at) +
						turn->follow_on_us));
		}
		zassert_true(turn->from_callback,
			     "period %u: the turnaround was not armed from "
			     "inside a callback - a pump running in thread "
			     "context has neither the instant nor the deadline",
			     period);

		/* The slave speaks. */
		(void)build_peer_frame(frame, RADIANT_CTRL_BURST_LAST_SEQ0,
				       peer_payload);
		zassert_equal(RADIANT_RADIO_OK_RC,
			      fake_radio_air_frame(t_tx +
						   RADIANT_TRANSFER_SLOT_REPLY_US,
						   frame, AIR_LEN));

		fake_radio_advance_past_tx(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
				      RADIANT_TRANSFER_REPLY_US);

		reply = last_tx_with_ctrl(RADIANT_CTRL_ACK_LAST_SEQ1);
		zassert_not_null(reply,
				 "period %u: the master did not answer 0xA2 "
				 "with 0xF2", period);
		zassert_equal(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
				      RADIANT_TRANSFER_REPLY_US,
			      reply->t_sync_at,
			      "period %u: the reply missed the 1560 us "
			      "turnaround", period);
		zassert_mem_equal(&reply->body[BODY_D0], bcast_payload, 8u,
				  "period %u: the acknowledgement did not carry "
				  "the broadcast buffer", period);
		zassert_equal(period + 1u,
			      count_tx_with_ctrl(RADIANT_CTRL_ACK_LAST_SEQ1),
			      "period %u: exactly one reply per exchange",
			      period);

		/* The exchange must not drag the master's phase: a master owns
		 * the slot grid, so the slave's reply must not re-anchor it. */
		if (period > 0u) {
			zassert_equal(PERIOD_US, t_tx - prev_slot,
				      "period %u: the slot clock moved by "
				      "something other than one period",
				      period);
		}
		prev_slot = t_tx;
	}

	drain();
	zassert_equal(8u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "the host was not told about every exchange");

	end_of_test();
}

/*
 * THE OTHER DIRECTION, AND THE ONE NOTHING TESTED: what a master PUTS ON THE
 * AIR when the host originates an acknowledged transfer.
 *
 * radiant_ant_acknowledge_message_tx() passed RADIANT_TIME_NEVER for as long as it
 * existed, which radiant_burst.c resolves to "about now" - the instant the host
 * happened to write, bearing no relation to the channel's slot grid. A peer
 * listens in a window a few hundred microseconds wide once per period, so a
 * packet at an arbitrary phase of 250 ms is heard essentially never. Measured
 * on hardware 2026-08-17: a master originated 20 acknowledged packets and a
 * healthy slave 150 of whose broadcasts arrived heard exactly 0 of them.
 *
 * Nothing failed anywhere. No suite called radiant_ant_acknowledge_message_tx() at
 * all, so the transmit instant of an originated transfer was never once
 * asserted - which is why an A/B on hardware got mis-read twice and reverted
 * once before this test existed. It is cheap and it is exact: ask mid-period,
 * on purpose, and require the packet on the next slot boundary.
 */
ZTEST(api, test_a_master_originates_acknowledged_data_on_its_own_slot)
{
	static const uint8_t ack_payload[8] = {
		0x33u, 0xA5u, 0x5Au, 0x01u, 0x02u, 0x03u, 0x04u, 0x05u
	};
	const struct fake_radio_arm *ack;
	radiant_time_t               t_tx;
	radiant_time_t               asked_at;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);

	/* Two quiet periods so the slot grid is established rather than being
	 * whatever the first transmit invented. */
	(void)run_one_quiet_period();
	t_tx = run_one_quiet_period();

	/*
	 * Ask at the WORST phase - half a period after the last slot. A real
	 * host is not much better: it writes on EVENT_TX plus its own USB
	 * latency, so it is never on the boundary either.
	 */
	fake_radio_advance_to(t_tx + (PERIOD_US / 2u));
	drain();
	asked_at = radiant_radio_now();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_acknowledge_message_tx(CH, 8u, ack_payload),
		      "the host's acknowledged write was refused");

	/* 0xAA: packet 0 of a one-packet transfer from a slot-opening role. */
	ack = last_tx_with_ctrl(RADIANT_CTRL_ACK_DATA_OPEN);
	zassert_not_null(ack,
			 "no acknowledged-data packet was armed at all "
			 "(a 0xAA transmit is what this call must produce)");

	zassert_equal(t_tx + PERIOD_US, ack->t_sync_at,
		      "acknowledged data must go out on the master's own next "
		      "slot (%u), not at %u - the peer is only listening on the "
		      "slot",
		      (unsigned)(t_tx + PERIOD_US), (unsigned)ack->t_sync_at);

	/*
	 * And stated as the property rather than the arithmetic, because that
	 * is what actually broke: it must NOT be "roughly now". Half a period
	 * of separation is far outside any arm lead, so this cannot pass by
	 * accident on a backend with a large one.
	 */
	zassert_true(ack->t_sync_at > asked_at + (PERIOD_US / 4u),
		     "the packet was placed %u us after the host asked, which "
		     "is the 'as soon as possible' behaviour, not a slot",
		     (unsigned)(ack->t_sync_at - asked_at));

	zassert_mem_equal(&ack->body[BODY_D0], ack_payload, 8u,
			  "the acknowledged packet did not carry the host's "
			  "payload");

	/* Let it transmit, miss its acknowledgement (nothing is answering) and
	 * fail, so the channel is idle for end_of_test(). */
	fake_radio_advance_past_close(ack->t_sync_at + RADIANT_TRANSFER_REPLY_US +
			      RADIANT_TRANSFER_ACK_GUARD_US + 99u);
	drain();

	end_of_test();
}

/*
 * A MASTER KEEPS ITS GRID AFTER ACKNOWLEDGED DATA AND BURSTS.
 *
 * Sniffed 2026-11-12 (archive/benchmarks/2026-11-12-master-acked-power/
 * README.md section 5): after every 0xAA a RadiANT master sent, its next
 * frame came two periods later, 100 of 100, and the Garmin slave logged one
 * RX_FAIL per message, whether the transfer completed or failed.
 *
 * The test above never saw it because it never let the next broadcast slot be
 * posted before the 0xAA write. On hardware it always is: the host writes its
 * broadcast on EVENT_TX and the 50 ms pump runs. The transfer then replaces
 * that pending MASTER_TX in the scheduler, which drops a replaced request
 * without a done(). The api binding still said "unheard MASTER_TX", so the
 * 0xAA's own done() was counted as a missed slot and pushed the clock a
 * second period.
 */

/* Two quiet periods, then the host's broadcast write that posts the next
 * slot - the state a real host leaves behind. Returns the last slot. */
static radiant_time_t master_with_next_slot_posted(void)
{
	radiant_time_t t_tx;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	(void)run_one_quiet_period();
	t_tx = run_one_quiet_period();
	fake_radio_advance_to(t_tx + (PERIOD_US / 2u));
	drain();
	host_writes_broadcast();
	zassert_true(radiant_sched_pending(CH),
		     "setup: the host's write did not post the next slot");
	return t_tx;
}

/* After a transfer whose packet 0 went out at `slot`, the master's next
 * broadcast must be one period later, with no slot counted missed. */
static void assert_next_broadcast_on_grid(radiant_time_t slot,
					  uint32_t missed0)
{
	const struct fake_radio_arm *next;

	drain();
	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	next = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
	zassert_not_null(next);
	zassert_true(next->t_sync_at > slot,
		     "no broadcast slot was armed after the transfer");
	zassert_equal(slot + PERIOD_US, next->t_sync_at,
		      "the next broadcast is %d us after the transfer's slot, "
		      "not one period (%u): the master skipped a slot "
		      "(slots_missed +%u)",
		      (int)(next->t_sync_at - slot), (unsigned)PERIOD_US,
		      (unsigned)(radiant_api_stats_get()->slots_missed -
				 missed0));
	zassert_equal(missed0, radiant_api_stats_get()->slots_missed,
		      "a transmitted transfer slot was counted missed");

	fake_radio_advance_past_close(next->t_sync_at + RADIANT_TRANSFER_SLOT_REPLY_US +
			      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
}

static void master_acked_data_keeps_grid(bool slave_answers)
{
	static const uint8_t ack_payload[8] = {
		0x33u, 0xA5u, 0x5Au, 0x01u, 0x02u, 0x03u, 0x04u, 0x05u
	};
	uint8_t                      frame[AIR_LEN];
	const struct fake_radio_arm *ack;
	radiant_time_t               t_tx;
	radiant_time_t               slot;
	uint32_t                     missed0;

	/* As an nRF54L15 reports its transmits: the grid does not follow them. */
	fake_radio_set_tx_offset_us(-2);
	t_tx = master_with_next_slot_posted();
	missed0 = radiant_api_stats_get()->slots_missed;

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_acknowledge_message_tx(CH, 8u, ack_payload));
	ack = last_tx_with_ctrl(RADIANT_CTRL_ACK_DATA_OPEN);
	zassert_not_null(ack, "no 0xAA was armed");
	slot = ack->t_sync_at;
	zassert_equal(t_tx + PERIOD_US, slot,
		      "the 0xAA did not take the slot the broadcast held");

	if (slave_answers) {
		(void)build_peer_frame(
			frame,
			radiant_transfer_reply_ctrl(RADIANT_CTRL_ACK_DATA_OPEN),
			peer_payload);
		zassert_equal(RADIANT_RADIO_OK_RC,
			      fake_radio_air_frame(
				      slot + RADIANT_TRANSFER_OPENER_REPLY_US,
				      frame, AIR_LEN));
	}
	fake_radio_advance_past_close(slot + RADIANT_TRANSFER_SLOT_REPLY_US +
			      RADIANT_TRANSFER_ACK_GUARD_US + 99u);
	drain();
	zassert_equal(slave_answers ? 1u : 0u,
		      count_channel_events(CH,
					   RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED),
		      "the transfer's outcome was not the one this case set up");
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_START),
		      "acknowledged data raised EVENT_TRANSFER_TX_START");

	assert_next_broadcast_on_grid(slot, missed0);
	end_of_test();
}

ZTEST(api, test_a_master_keeps_its_grid_after_acknowledged_data)
{
	master_acked_data_keeps_grid(true);
}

ZTEST(api, test_a_master_keeps_its_grid_after_unacknowledged_acked_data)
{
	master_acked_data_keeps_grid(false);
}

ZTEST(api, test_a_master_keeps_its_grid_after_a_burst)
{
	uint8_t blk_a[8] = { 0xA0u, 0xA1u, 0xA2u, 0xA3u, 0xA4u, 0xA5u, 0xA6u, 0xA7u };
	uint8_t blk_b[8] = { 0xB0u, 0xB1u, 0xB2u, 0xB3u, 0xB4u, 0xB5u, 0xB6u, 0xB7u };
	uint8_t                      frame[AIR_LEN];
	const struct fake_radio_arm *p0;
	const struct fake_radio_arm *p1;
	radiant_time_t               t_tx;
	uint32_t                     missed0;

	t_tx = master_with_next_slot_posted();
	missed0 = radiant_api_stats_get()->slots_missed;

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_burst_tx(CH, 8u, blk_a, RADIANT_ANT_BURST_SEGMENT_START));
	p0 = last_tx_with_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0);
	zassert_not_null(p0, "burst packet 0 was not armed");
	zassert_equal(t_tx + PERIOD_US, p0->t_sync_at,
		      "burst packet 0 did not take the slot the broadcast held");

	(void)build_peer_frame(frame,
			       radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0),
			       peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(p0->t_sync_at + 2209u,
					   frame, AIR_LEN));
	fake_radio_advance_to(p0->t_sync_at + 2209u + 200u);
	drain();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_burst_tx(CH, 8u, blk_b, RADIANT_ANT_BURST_SEGMENT_END));
	p1 = last_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ1);
	zassert_not_null(p1, "burst packet 1 was not armed");

	(void)build_peer_frame(frame,
			       radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_LAST_SEQ1),
			       peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(p1->t_sync_at + RADIANT_TRANSFER_REPLY_US,
					   frame, AIR_LEN));
	fake_radio_advance_past_close(p1->t_sync_at + RADIANT_TRANSFER_REPLY_US +
			      RADIANT_TRANSFER_ACK_GUARD_US + 99u);
	drain();
	zassert_equal(1u, count_channel_events(CH,
					       RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED),
		      "the burst did not complete");
	/* EVENT_TRANSFER_TX_START (0x0A): once, for packet 0, before the
	 * completion. */
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_START),
		      "a two-packet burst raised %u TX_START",
		      count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_START));
	zassert_true(index_of_channel_event(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_START) <
			     index_of_channel_event(CH,
						    RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED),
		     "TX_START came after TX_COMPLETED");

	assert_next_broadcast_on_grid(p0->t_sync_at, missed0);
	end_of_test();
}

/*
 * A POWER CHANGE AFTER OPEN REACHES EVERY PACKET, NOT ONLY BROADCASTS.
 *
 * The transfer engine copied the channel's power once, at open, and 0x60 on
 * an open channel only changed what broadcasts read. A host that opened and
 * then set level 0 (ant_ack_pair.py does exactly that) sent its broadcasts at
 * -20 dBm and its acknowledged data, bursts and acknowledgements at the open
 * power: sniffed 2026-11-12, 0x0A at -64..-70 dBm and the interleaved 0xAA at
 * -34..-42. Every link test run that way was ~25 dB hotter on those packets
 * than it claimed. Nothing here could see it: no test changed power after
 * open, and the fake radio records the power of every arm.
 */
static void assert_tx_power(const struct fake_radio_arm *a, int8_t dbm,
			    const char *what)
{
	zassert_not_null(a, "%s was not armed", what);
	zassert_false(a->power.use_raw, "%s asked for a raw power", what);
	zassert_equal(dbm, a->power.dbm,
		      "%s went out at %d dBm, not the %d dBm the host set after "
		      "open", what, (int)a->power.dbm, (int)dbm);
}

ZTEST(api, test_a_power_change_after_open_reaches_acked_data_and_acks)
{
	static const uint8_t ack_payload[8] = {
		0x33u, 0xA5u, 0x5Au, 0x01u, 0x02u, 0x03u, 0x04u, 0x05u
	};
	uint8_t                      frame[AIR_LEN];
	const struct fake_radio_arm *bc;
	const struct fake_radio_arm *ack;
	radiant_time_t               t_tx;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	host_writes_broadcast();
	t_tx = run_one_master_slot();
	/* The open power must differ from level 0, else this passes on the
	 * bug. */
	bc = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
	zassert_not_null(bc);
	zassert_not_equal(-20, (int)bc->power.dbm,
			  "setup: the channel opened at -20 dBm already");

	/* Set inside the turnaround, before it closes: the turnaround's
	 * completion posts the next slot and takes the power then, as it takes
	 * the payload (a change after the close reaches the slot after next). */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_tx_power_set(
			      CH, (uint8_t)RADIANT_WIRE_RADIO_TX_POWER_LVL_0, 0u));
	fake_radio_advance_past_close(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
				      RADIANT_TRANSFER_ACK_GUARD_US + 9u);

	/* The slave's acknowledged data, answered by the master's 0xF2. */
	host_writes_broadcast();
	t_tx = run_one_master_slot();
	assert_tx_power(last_tx_with_ctrl(RADIANT_CTRL_BROADCAST), -20,
			"the broadcast");
	(void)build_peer_frame(frame, RADIANT_CTRL_BURST_LAST_SEQ0, peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US,
					   frame, AIR_LEN));
	fake_radio_advance_past_tx(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
			      RADIANT_TRANSFER_REPLY_US);
	assert_tx_power(last_tx_with_ctrl(RADIANT_CTRL_ACK_LAST_SEQ1), -20,
			"the master's acknowledgement (0xF2)");
	drain();

	/* The master's own acknowledged data. */
	(void)run_one_quiet_period();
	t_tx = run_one_quiet_period();
	fake_radio_advance_to(t_tx + (PERIOD_US / 2u));
	drain();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_acknowledge_message_tx(CH, 8u, ack_payload));
	ack = last_tx_with_ctrl(RADIANT_CTRL_ACK_DATA_OPEN);
	assert_tx_power(ack, -20, "the acknowledged data (0xAA)");

	fake_radio_advance_past_close(ack->t_sync_at + RADIANT_TRANSFER_REPLY_US +
			      RADIANT_TRANSFER_ACK_GUARD_US + 99u);
	drain();

	end_of_test();
}

ZTEST(api, test_a_power_change_after_open_reaches_burst_packets)
{
	uint8_t blk_a[8] = { 0xA0u, 0xA1u, 0xA2u, 0xA3u, 0xA4u, 0xA5u, 0xA6u, 0xA7u };
	uint8_t blk_b[8] = { 0xB0u, 0xB1u, 0xB2u, 0xB3u, 0xB4u, 0xB5u, 0xB6u, 0xB7u };
	uint8_t                      frame[AIR_LEN];
	const struct fake_radio_arm *p0;
	const struct fake_radio_arm *p1;
	radiant_time_t               t_tx;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	(void)run_one_quiet_period();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_tx_power_set(
			      CH, (uint8_t)RADIANT_WIRE_RADIO_TX_POWER_LVL_1, 0u));
	(void)run_one_quiet_period();
	t_tx = run_one_quiet_period();
	assert_tx_power(last_tx_with_ctrl(RADIANT_CTRL_BROADCAST), -12,
			"the broadcast");
	fake_radio_advance_to(t_tx + (PERIOD_US / 2u));
	drain();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_burst_tx(CH, 8u, blk_a, RADIANT_ANT_BURST_SEGMENT_START));
	p0 = last_tx_with_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0);
	assert_tx_power(p0, -12, "burst packet 0 (0x8A)");

	(void)build_peer_frame(frame,
			       radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0),
			       peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(p0->t_sync_at + 2209u,
					   frame, AIR_LEN));
	fake_radio_advance_to(p0->t_sync_at + 2209u + 200u);
	drain();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_burst_tx(CH, 8u, blk_b, RADIANT_ANT_BURST_SEGMENT_END));
	p1 = last_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ1);
	assert_tx_power(p1, -12, "burst packet 1 (0xB2)");

	/* Nobody acknowledges packet 1; let the transfer fail and the channel
	 * settle back onto its broadcasts. */
	fake_radio_advance(PERIOD_US);
	drain();
	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	p1 = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
	zassert_not_null(p1);
	fake_radio_advance_past_close(p1->t_sync_at + RADIANT_TRANSFER_SLOT_REPLY_US +
			      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
	end_of_test();
}

/*
 * AND IT MUST ANSWER BEFORE THE HOST HAS EVER WRITTEN A PAGE.
 *
 * api_xfer_broadcast() used to refuse whenever the channel's broadcast buffer
 * had not been written, on the reading that "every captured acknowledgement
 * carried the acknowledger's own broadcast buffer" was a precondition rather
 * than a statement about content. The refusal returns before ops->rx_data, so
 * the packet was neither acknowledged NOR passed to the host - it vanished.
 *
 * On a master that is a startup window. ON A SLAVE IT IS FOREVER: nothing ever
 * writes broadcast data to a channel opened to listen on, so a slave could not
 * acknowledge anything for the whole life of the channel. Measured on hardware
 * 2026-08-17 - a slave receiving 150 of the master's broadcasts perfectly
 * reported zero of its acknowledged packets, and staging one broadcast by hand
 * fixed it outright.
 *
 * The master is the testable half here (a tracking slave needs a peer to
 * acquire from first), and it exercises the same branch: no
 * host_writes_broadcast() anywhere below.
 */
ZTEST(api, test_a_master_answers_before_the_host_has_written_a_broadcast)
{
	uint8_t                      frame[AIR_LEN];
	const struct fake_radio_arm *reply;
	radiant_time_t               t_tx;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);

	/* Deliberately no host_writes_broadcast(): the master transmits its
	 * zeroed buffer, which is what api_post_master_tx() already does. */
	t_tx = run_one_master_slot();

	(void)build_peer_frame(frame, RADIANT_CTRL_BURST_LAST_SEQ0, peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US,
					   frame, AIR_LEN));
	fake_radio_advance_past_tx(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
			      RADIANT_TRANSFER_REPLY_US);

	reply = last_tx_with_ctrl(RADIANT_CTRL_ACK_LAST_SEQ1);
	zassert_not_null(reply,
			 "an acknowledged packet arriving before the host has "
			 "written a page was not answered - a slave is in this "
			 "state permanently");

	/* Counted, so "acknowledged with zeros" stays visible rather than
	 * becoming an invisible default. */
	zassert_true(radiant_api_stats_get()->acks_from_unwritten_buffer > 0u,
		     "the unwritten-buffer acknowledgement was not counted");

	/* And the host must be told about the packet, which the refusal also
	 * used to swallow. */
	drain();
	zassert_equal(1u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "the host was not told about the acknowledged packet");

	end_of_test();
}

/*
 * H3. A listening master's own transmit produced no done() at all: hal_tx()
 * called the tx callback before end_armed(); api_sched_tx() posted the
 * turnaround; radiant_sched_request_rx() called drop_slot() on the still-
 * in-flight slot, aborting the armed op; end_armed() then returned with
 * nothing armed to finish. Every period, on every listening master. Cost: a
 * closing channel never finished closing if the close raced a master slot,
 * and radiant_radio_abort() fired on the real radio from inside a completed
 * transmit's own ISR, 4x/s.
 */
ZTEST(api, test_the_masters_own_transmit_produces_a_done)
{
	uint32_t before;
	uint32_t slots;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);

	before = radiant_api_stats_get()->sched_dones;

	for (slots = 0u; slots < 4u; slots++) {
		/* The turnaround runs out empty too, so each period
		 * contributes exactly two completed operations. */
		(void)run_one_quiet_period();
	}

	/* Two per period: transmit + turnaround. The bug produced only one
	 * (the turnaround's), so >= would pass while broken - equality is
	 * the whole test. */
	zassert_equal(8u, radiant_api_stats_get()->sched_dones - before,
		      "a listening master's own transmit lost its completion");

	end_of_test();
}

/*
 * H2's fingerprint: do the master's own 0x0A broadcasts continue after an
 * exchange? If they stop, the transfer is wedged (api_pump_locked() skips a
 * channel whose transfer engine isn't idle, so the whole broadcast slot goes
 * with it); if they continue with only the reply missing, the fault is in
 * the receive/decide path instead.
 */
ZTEST(api, test_the_master_keeps_broadcasting_after_an_exchange)
{
	uint8_t        frame[AIR_LEN];
	radiant_time_t t_tx;
	uint32_t       after_exchange;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);

	host_writes_broadcast();
	t_tx = run_one_master_slot();

	(void)build_peer_frame(frame, RADIANT_CTRL_BURST_LAST_SEQ0, peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US,
					   frame, AIR_LEN));
	fake_radio_advance_past_tx(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
			      RADIANT_TRANSFER_REPLY_US);
	zassert_not_null(last_tx_with_ctrl(RADIANT_CTRL_ACK_LAST_SEQ1),
			 "the exchange itself did not happen");

	after_exchange = count_tx_with_ctrl(RADIANT_CTRL_BROADCAST);

	/* Three more periods, each with a quiet turnaround. */
	(void)run_one_quiet_period();
	(void)run_one_quiet_period();
	(void)run_one_quiet_period();

	zassert_equal(after_exchange + 3u,
		      count_tx_with_ctrl(RADIANT_CTRL_BROADCAST),
		      "the master stopped broadcasting after an exchange");

	end_of_test();
}

/*
 * A host's broadcast write must be accepted while the master is acknowledging
 * a slave. It used to be refused with TRANSFER_IN_PROGRESS whenever the
 * transfer engine was not idle, and TX_REPLY is not idle - but the host
 * started nothing, and a real ANT stick accepts the write. On a USB master the
 * host's write on EVENT_TX lands inside the ~3.7 ms reply about once per 280
 * exchanges; ant_ack_gate.py logged each one as "peer command refused:
 * 004e1f" and failed the run, and the payload never reached the air.
 *
 * Accepting must not change the reply already in flight: it carries the
 * buffer as it was when the slave's frame arrived. The new payload goes out
 * on the next slot.
 */
ZTEST(api, test_a_broadcast_write_during_an_ack_reply_is_accepted)
{
	static const uint8_t next_payload[8] = {
		0x10u, 0xBEu, 0xFFu, 0x50u, 0xDFu, 0x12u, 0x65u, 0x01u
	};
	uint8_t                      frame[AIR_LEN];
	const struct fake_radio_arm *reply;
	const struct fake_radio_arm *tx;
	radiant_time_t               t_tx;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);

	host_writes_broadcast();
	t_tx = run_one_master_slot();

	(void)build_peer_frame(frame, RADIANT_CTRL_BURST_LAST_SEQ0, peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US,
					   frame, AIR_LEN));
	fake_radio_advance_past_frame(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US);
	reply = last_tx_with_ctrl(RADIANT_CTRL_ACK_LAST_SEQ1);
	zassert_true(reply != NULL && !reply->terminated,
		     "the reply was not in flight - the write below would not "
		     "be testing anything");

	/* Not host_writes_broadcast(): that writes bcast_payload, and the
	 * assertions below need a payload the reply must NOT carry. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_broadcast_message_tx(CH, 8u, next_payload),
		      "a broadcast write was refused while the master was "
		      "acknowledging its slave - the host started no transfer");

	fake_radio_advance_past_tx(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
			      RADIANT_TRANSFER_REPLY_US);
	reply = last_tx_with_ctrl(RADIANT_CTRL_ACK_LAST_SEQ1);
	zassert_not_null(reply, "the exchange itself did not happen");
	zassert_mem_equal(&reply->body[BODY_D0], bcast_payload, 8u,
			  "the reply in flight picked up the write made during "
			  "it - it must carry the buffer it was built from");

	/* The turnaround's completion posts the next slot (after the write
	 * above, so it carries next_payload); if it has not, the event-thread
	 * pump does. Not run_one_quiet_period(): that would overwrite
	 * next_payload with bcast_payload. */
	if (!radiant_sched_pending(CH)) {
		run_housekeeping();
	}
	tx = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
	zassert_not_null(tx);
	zassert_false(tx->terminated, "no new slot was armed after the reply");
	zassert_mem_equal(&tx->body[BODY_D0], next_payload, 8u,
			  "the write accepted during the reply did not go out on "
			  "the next slot");

	end_of_test();
}

/*
 * The H2 watchdog. The wedge is synthesised with radiant_sched_cancel(),
 * which is the exact shape of the real failure: cancelling is silent, so no
 * done() arrives, the transfer engine is left mid-reply with nothing armed,
 * and api_feed_xfer_terminal() (reachable only from a completion) never
 * runs. Before the watchdog that state was permanent. The sleeps here
 * deliberately hand control to the event thread since housekeeping is the
 * subject, and the radio is quiet by then.
 */
ZTEST(api, test_a_wedged_reply_is_recovered_by_housekeeping)
{
	uint8_t        frame[AIR_LEN];
	radiant_time_t t_tx;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);

	host_writes_broadcast();
	t_tx = run_one_master_slot();

	/* Put the engine into TX_REPLY with the reply armed... */
	(void)build_peer_frame(frame, RADIANT_CTRL_BURST_LAST_SEQ0, peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US,
					   frame, AIR_LEN));
	fake_radio_advance_past_frame(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US);

	/* ...and take the arm away without telling anyone. */
	zassert_equal(RADIANT_RADIO_OK_RC, radiant_sched_cancel(CH));
	zassert_false(radiant_sched_pending(CH),
		      "the wedge was not set up: something is still pending");
	zassert_equal(0u, radiant_api_stats_get()->xfer_watchdogs,
		      "the watchdog fired before it should have");

	/* One housekeeping interval to notice the engine is stuck... */
	api_housekeep_passes();
	zassert_equal(0u, radiant_api_stats_get()->xfer_watchdogs,
		      "the watchdog must not fire on the first observation - "
		      "it is a deadline, not a level");

	/* ...then a deadline's worth of the RADIO's clock, which is the one the
	 * watchdog reasons about. Real time and virtual time are different
	 * clocks here and only one of them is the deadline. */
	fake_radio_advance(((uint64_t)RADIANT_API_XFER_WATCHDOG_MS * 1000u) + 1000u);
	api_housekeep_passes();

	zassert_equal(1u, radiant_api_stats_get()->xfer_watchdogs,
		      "a transfer left non-idle with nothing armed was never "
		      "recovered");

	end_of_test();
}

/*
 * A master owns its grid: what its transmits report does not move it. The nRF backend
 * reports each one a constant 1 or 2 us before the instant it was asked for, and until
 * 2026-12-26 the next slot was set from that report, so a 120 Hz master ran up to 240 ppm
 * fast. The turnaround is another matter: the slave answers what was on the air, so
 * it does follow the report.
 */
ZTEST(api, test_a_constant_transmit_offset_does_not_move_the_grid)
{
	static const int32_t offset_us[] = { -9, -2, 2 };
	radiant_time_t       t0 = 0u;
	uint32_t             n = 0u;
	/* api_stats survives radiant_ant_stack_reset() - only radiant_ant_init() zeroes it, and
	 * that runs once for the suite - so these counters are cumulative across
	 * every test that ran before this one. Baseline them, or this asserts
	 * "no test has ever missed a slot", which is a fact about test ORDER. */
	const uint32_t missed0 = radiant_api_stats_get()->slots_missed;
	const uint32_t failed0 = radiant_api_stats_get()->sched_failed;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);

	for (uint32_t k = 0u; k < ARRAY_SIZE(offset_us); k++) {
		fake_radio_set_tx_offset_us(offset_us[k]);
		for (uint32_t i = 0u; i < 5u; i++, n++) {
			const radiant_time_t         t_tx = run_one_quiet_period();
			const struct fake_radio_arm *turn = last_arm_of(FAKE_RADIO_ARM_RX);
			/* The slot after a change was armed before it, unless the
			 * write armed it again. */
			const int32_t                off = (i != 0u || IS_ENABLED(CONFIG_RADIANT_MASTER_LATE_WRITE))
							   ? offset_us[k]
						   : (k != 0u) ? offset_us[k - 1u] : 0;

			if (n == 0u) {
				t0 = t_tx;
			}
			zassert_equal(t0 + (radiant_time_t)n * PERIOD_US, t_tx,
				      "slot %u is %d us off the grid at %d us", n,
				      (int)(t_tx - t0 - (radiant_time_t)n * PERIOD_US),
				      (int)off);
			zassert_not_null(turn);
			zassert_equal(t_tx + (radiant_time_t)(int64_t)off +
					      RADIANT_TRANSFER_SLOT_REPLY_US -
					      CONFIG_RADIANT_MASTER_REPLY_EARLY_US,
				      turn->t_open,
				      "slot %u: the turnaround does not follow the frame", n);
		}
	}

	/* And nothing about it is visible from the outside: no missed slots, no
	 * failures, no host event. */
	zassert_equal(missed0, radiant_api_stats_get()->slots_missed);
	zassert_equal(failed0, radiant_api_stats_get()->sched_failed);

	end_of_test();
}

/* ---------------------------------------------------------------------------
 * The slave side: a background scan. radiant_search.c's own decisions are
 * tested by its module suite; what's wrong lived in what radiant_api.c did
 * with the answer.
 * ---------------------------------------------------------------------------
 */

/*
 * A host's broadcast with the extended tail (lib config ALL_EXT_FIELDS):
 *     [channel][d0..d7][flag][devnum lo][devnum hi][device type][trans type]
 * See radiant_event.h's layout comment; index 9 is the flag byte since the
 * payload is always 8.
 */
#define EXT_FLAG   9u
#define EXT_NUM_LO 10u
#define EXT_NUM_HI 11u
#define EXT_DTYPE  12u

static uint32_t count_bcast_from(uint16_t device_number)
{
	uint32_t n = 0u;
	uint32_t i;

	for (i = 0u; i < n_msg && i < MSGLOG_MAX; i++) {
		const struct msg_rec *m = &msglog[i];
		uint16_t              num;

		if (m->id != (uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID ||
		    m->len < (EXT_DTYPE + 1u)) {
			continue;
		}
		if ((m->data[EXT_FLAG] & (uint8_t)RADIANT_WIRE_EXT_FLAG_CHANNEL_ID) == 0u) {
			continue;
		}
		num = (uint16_t)((uint16_t)m->data[EXT_NUM_LO] |
				 ((uint16_t)m->data[EXT_NUM_HI] << 8));
		if (num == device_number) {
			n++;
		}
	}
	return n;
}

/* Zwift's actual discovery channel: SLAVE_RX_ONLY, network 0, extended
 * assignment ALWAYS_SEARCH, wildcard channel ID. Not MESG_OPEN_RX_SCAN_MODE -
 * Zwift never sends 0x5B. Written out rather than via open_channel() since
 * the assignment bytes ARE the scenario. */
static void open_background_scan_channel(void)
{
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_lib_config_set((uint8_t)RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH, bg_scan_type, 0u,
					  (uint8_t)RADIANT_WIRE_EXT_PARAM_ALWAYS_SEARCH));
	/* Wildcard in all three fields: find anything. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(CH));
}

/* The armed search window and its filters, source of the device numbers used
 * below. A sweep set only matches 8 device-number low bytes at a time, so
 * reading the low byte from the actually-armed window (rather than
 * hardcoding one) makes the frame match by construction. */
static const struct fake_radio_arm *armed_search_window(void)
{
	const struct fake_radio_arm *w = last_arm_of(FAKE_RADIO_ARM_RX);

	zassert_not_null(w, "no search window was armed at all");
	zassert_false(w->terminated,
		      "the window found had already run - the sweep stopped");
	if (radiant_radio_caps_get()->filter_wildcard_dev) {
		/* Short match (the *_short_match twins): one wild_last filter. */
		zassert_equal(1u, w->n_filters, "short match arms one filter");
		zassert_true(w->filters[0].wild_last);
		return w;
	}
	zassert_true(w->n_filters >= 2u,
		     "the nRF caps preset gives eight filters per window; got %u",
		     w->n_filters);
	return w;
}

static void air_device(const struct fake_radio_arm *w, uint8_t filter_index,
		       uint16_t number_hi, uint8_t dev_type, uint32_t at_offset_us,
		       uint16_t *out_number)
{
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;
	/* A wild_last window hears any devnum_lo: give each filter_index its
	 * own (0x00, 0x37, ...), so 0x0500/0x0600 devices stay distinct and a
	 * named 0xCC00 still matches. */
	uint16_t number = (uint16_t)(number_hi |
				     (w->filters[0].wild_last
					      ? (uint8_t)(filter_index * 0x37u)
					      : w->filters[filter_index].addr[2]));

	len = fake_radio_build_ant_frame(frame, number, dev_type, 5u, peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(w->t_open + at_offset_us, frame, len),
		      "could not put device %u on the air", (unsigned int)number);
	*out_number = number;
}

/*
 * Fix in api_search_acquired(): a background scan must never leave. It used
 * to call radiant_channel_on_acquired() for every match regardless of mode,
 * which unconditionally sets TRACKING - so the first sensor to answer
 * converted the scan into an ordinary tracked channel and every other sensor
 * became invisible (symptom: Zwift's pairing screen showed one sensor, a
 * different one each run).
 *
 * Two devices in the SAME window is the sharp half: if the channel left the
 * search on the first frame, the second has nowhere to be delivered. A third
 * device in a LATER window proves the sweep itself kept running.
 */
static void test_a_background_scan_reports_every_device_not_only_the_first_body(void)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev_a;
	uint16_t                     dev_b;
	uint16_t                     dev_c;
	uint32_t                     op_first;

	open_background_scan_channel();

	w = armed_search_window();
	op_first = w->op;

	/* A power meter and a heart rate monitor, both inside one dwell. */
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev_a);
	air_device(w, 1u, 0x0600u, 0x78u, 5000u, &dev_b);

	fake_radio_advance_past_close(w->t_close);
	drain();

	zassert_true(count_bcast_from(dev_a) >= 1u,
		     "the first device to answer was never reported at all - "
		     "this is not the scan bug, the scan is not working");
	zassert_true(count_bcast_from(dev_b) >= 1u,
		     "device %u answered the same window as device %u and the "
		     "host was never told: the scan converted itself to a "
		     "tracked channel on the first match",
		     (unsigned int)dev_b, (unsigned int)dev_a);

	/* Still searching: a scan channel reading TRACKING has been acquired,
	 * and is one radiant_search_end() away from discovering nothing else
	 * for the rest of the session. */
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH),
		      "a background scan must never leave the search - state %d",
		      (int)radiant_channel_state_get(CH));

	/* A third device, in whatever window the sweep moved on to. */
	run_housekeeping();
	w = armed_search_window();
	zassert_not_equal(op_first, w->op,
			  "the sweep did not move on to a second window");

	air_device(w, 0u, 0x0700u, 0x11u, 1000u, &dev_c);
	fake_radio_advance_past_close(w->t_close);
	drain();

	zassert_true(count_bcast_from(dev_c) >= 1u,
		     "device %u was found by a later window and not reported - "
		     "the sweep stopped serving the scan channel",
		     (unsigned int)dev_c);
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH));

	end_of_test();
}

ZTEST(api, test_a_background_scan_reports_every_device_not_only_the_first)
{
	api_long_match();
	bg_scan_type = (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY;
	test_a_background_scan_reports_every_device_not_only_the_first_body();
}

/* The same scan assigned as a BIDIRECTIONAL slave (0x00) with ALWAYS_SEARCH:
 * what tools/ant_scan_rate.py sends. Every other scan test uses 0x40, so this
 * combination had no test when the Pro Micro reported 0 sightings from it on
 * 2026-11-12. */
ZTEST(api, test_bidir_a_background_scan_reports_every_device_not_only_the_first)
{
	api_long_match();
	bg_scan_type = (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE;
	test_a_background_scan_reports_every_device_not_only_the_first_body();
	bg_scan_type = (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY;
}

/*
 * The same scan on the shipping short match (ADR 0022, the nRF preset's
 * default since backend drift item 7): the sweep is ONE window with one
 * wild_last filter, so any devnum_lo is heard, and the device number comes
 * from the received address byte (wild_value), not from a filter. Two
 * devices whose low bytes no single long-match set holds together, in one
 * window, then a third in the next.
 */
static void wild_air(const struct fake_radio_arm *w, uint16_t number,
		     uint8_t dev_type, uint32_t at_offset_us)
{
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;

	len = fake_radio_build_ant_frame(frame, number, dev_type, 5u, peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(w->t_open + at_offset_us, frame, len));
}

static const struct fake_radio_arm *armed_wild_window(void)
{
	const struct fake_radio_arm *w = last_arm_of(FAKE_RADIO_ARM_RX);

	zassert_not_null(w, "no search window was armed at all");
	zassert_false(w->terminated, "the window found had already run");
	zassert_equal(1u, w->n_filters, "short match arms one wildcard filter");
	zassert_true(w->filters[0].wild_last);
	return w;
}

ZTEST(api, test_a_short_match_scan_hears_any_device_number_in_one_window)
{
	const struct fake_radio_arm *w;
	uint32_t op_first;

	zassert_true(radiant_radio_caps_get()->filter_wildcard_dev);
	open_background_scan_channel();

	w = armed_wild_window();
	op_first = w->op;
	wild_air(w, 0x0512u, 0x0Bu, 1000u);
	wild_air(w, 0x06A7u, 0x78u, 5000u);
	fake_radio_advance_past_close(w->t_close);
	drain();

	zassert_true(count_bcast_from(0x0512u) >= 1u, "device 0x0512 not reported");
	zassert_true(count_bcast_from(0x06A7u) >= 1u, "device 0x06A7 not reported");
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH));

	run_housekeeping();
	w = armed_wild_window();
	zassert_not_equal(op_first, w->op, "the sweep did not move on");
	wild_air(w, 0x07F0u, 0x11u, 1000u);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_true(count_bcast_from(0x07F0u) >= 1u, "device 0x07F0 not reported");

	end_of_test();
}

/* Broadcasts delivered on one channel, whatever device they came from. */
static uint32_t count_bcast_on(uint8_t ch)
{
	uint32_t n = 0u;
	uint32_t i;

	for (i = 0u; i < n_msg && i < MSGLOG_MAX; i++) {
		if (msglog[i].id == (uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID &&
		    msglog[i].len >= 1u && msglog[i].data[0] == ch) {
			n++;
		}
	}
	return n;
}

/*
 * Run virtual time forward while letting the event thread keep up. fake_radio
 * fires events on the calling thread, so a single long advance would starve
 * the sweep as a pure harness artefact; api_housekeep() only runs when this
 * thread blocks. So: step to the next due event (max 20 ms), deliver, yield.
 * This is the one place in the file that sleeps with operations armed -
 * deliberate, since the subject IS the event thread's pump racing a busy
 * radio. Assertions fed by this are lower bounds over a long window, not
 * exact orderings, which is what makes it safe.
 */
static void run_virtual_us(uint64_t total_us)
{
	uint64_t elapsed = 0u;

	while (elapsed < total_us) {
		radiant_time_t due = fake_radio_next_due();
		radiant_time_t now = radiant_radio_now();
		uint32_t       step = 20000u;

		if (due != RADIANT_TIME_NEVER) {
			uint32_t d = (uint32_t)(due - now); /* wrap-safe */

			if (d < step) {
				step = d + 1u;
			}
		}
		fake_radio_advance(step);
		elapsed += step;
		drain();
		k_sleep(K_MSEC(1));
	}
}

/* One sensor's frames for the whole run, on its own period. */
static void air_repeating(uint16_t number, uint8_t dev_type, radiant_time_t t_first,
			  uint32_t count)
{
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len = fake_radio_build_ant_frame(frame, number, dev_type, 5u,
						 peer_payload);

	(void)fake_radio_air_master(t_first, PERIOD_US, count, frame, len);
}

/*
 * The second bug: Zwift keeps its wildcard scan channel open alongside
 * already-paired channels and expects to keep discovering while they track.
 * A real capture showed that stopping dead - with one channel receiving at
 * 4 Hz, the scan reported zero devices for 25 s then 35 s across six scan
 * cycles - the sweep was getting no radio at all. api_post_search_window()
 * posts the sweep as radiant_sched.c's CONTINUOUS form so the scheduler fits
 * chunks into the gaps between tracked slots; this test asserts that claim.
 *
 * Twelve seconds is one and a half full sweeps (32 sets x 260 ms = 8.32 s),
 * so a healthy sweep must reach every set regardless of phase at tracking
 * start.
 */
static void test_the_scan_keeps_finding_devices_while_another_channel_tracks_body(void)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev_a;
	const uint16_t               dev_b = 0x04A5u;
	radiant_time_t               t_acq;
	uint32_t                     scan_before;

	open_background_scan_channel();

	/* A second channel, ordinary wildcard slave - this is what Zwift opens
	 * for a sensor it has just paired. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(1u,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(1u, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(1u, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(1u, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(1u));

	/* Device A alone in the first window (B not on air yet), so which
	 * channel takes which sensor is a fact, not a race. */
	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev_a);
	t_acq = w->t_open + 1000u;
	fake_radio_advance_past_close(w->t_close);
	drain();

	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u),
		      "channel 1 did not acquire the only device on the air");

	/* From here A keeps its slot and B is simply present, all run long. */
	air_repeating(dev_a, 0x0Bu, t_acq + PERIOD_US, 48u);
	air_repeating(dev_b, 0x78u, t_acq + (PERIOD_US / 3u), 48u);

	scan_before = count_bcast_on(0u);
	run_virtual_us(12000000u);

	zassert_true(count_bcast_on(1u) > 0u,
		     "channel 1 stopped tracking, so this test is not measuring "
		     "what it claims to measure");
	zassert_true(count_bcast_from(dev_b) >= 1u,
		     "device %u was on the air for 12 s - one and a half full "
		     "sweeps - and the scan channel never reported it while "
		     "channel 1 was tracking. scan reports: %u before, %u after; "
		     "tracked packets: %u",
		     (unsigned int)dev_b, scan_before, count_bcast_on(0u),
		     count_bcast_on(1u));

	(void)radiant_ant_channel_close(1u);
	(void)radiant_ant_channel_close(CH);
	fake_radio_advance(1000u);
	drain();

	/* end_of_test()'s ending, minus the one violation this test always
	 * provokes: 12 s of tracked channel + sweep is a few hundred arm
	 * calls against a 64-entry mock log, so FAKE_RADIO_VIOL_LOG_FULL here
	 * is the harness running out of room, not a firmware contract
	 * violation. Every other code still fails the test. */
	zassert_true(fake_radio_is_idle(), "radio not idle: %s",
		     fake_radio_busy_reason());
	for (uint32_t i = 0u; i < fake_radio_viol_count() &&
			      i < (uint32_t)FAKE_RADIO_VIOL_MAX; i++) {
		enum fake_radio_viol code = fake_radio_viol(i)->code;

		/* NONE is a slot the violation log itself overflowed past. */
		zassert_true(code == FAKE_RADIO_VIOL_LOG_FULL ||
				     code == FAKE_RADIO_VIOL_NONE,
			     "contract violation: %s",
			     fake_radio_viol_name(code));
	}
}

ZTEST(api, test_the_scan_keeps_finding_devices_while_another_channel_tracks)
{
	api_long_match();
	bg_scan_type = (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY;
	test_the_scan_keeps_finding_devices_while_another_channel_tracks_body();
}

/* The same scan assigned as a BIDIRECTIONAL slave (0x00) with ALWAYS_SEARCH:
 * what tools/ant_scan_rate.py sends. Every other scan test uses 0x40, so this
 * combination had no test when the Pro Micro reported 0 sightings from it on
 * 2026-11-12. */
ZTEST(api, test_bidir_the_scan_keeps_finding_devices_while_another_channel_tracks)
{
	api_long_match();
	bg_scan_type = (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE;
	test_the_scan_keeps_finding_devices_while_another_channel_tracks_body();
	bg_scan_type = (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY;
}

/*
 * A channel that names its device must not wait for the round robin: since
 * devnum_lo picks a channel's device out to exactly one sweep set,
 * radiant_search_begin() pushes that set to the front, so acquisition should
 * cost one dwell, not one sweep.
 *
 * Measured 2026-08-10, one channel already tracking: ch1 (dev 8265, nothing
 * else tracking) acquired in 0.24 s; ch2 (dev 20329, ch1 tracking) took
 * 18.72 s though the device was on air throughout - the steer wasn't being
 * honoured.
 *
 * Device B is placed 16 sets (~4.2 s of round robin) from the sweep's
 * position when channel 2 opens, so passing inside the 2 s budget can only
 * be the steer, not the cursor arriving naturally.
 */
static void test_a_named_device_is_steered_to_rather_than_waited_for_run(void)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev_a;
	uint16_t                     dev_b;
	uint8_t                      lo_now;
	radiant_time_t               t_acq;

	open_background_scan_channel();

	/* Channel 1: an ordinary wildcard slave. It acquires device A and then
	 * holds the radio to a 4 Hz tracked slot for the rest of the run, which
	 * is the condition the bug needs. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(1u,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(1u, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(1u, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(1u, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(1u));

	w = armed_search_window();
	lo_now = w->filters[0].addr[2];
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev_a);
	t_acq = w->t_open + 1000u;
	fake_radio_advance_past_close(w->t_close);
	drain();

	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u),
		      "setup: channel 1 did not acquire the only device on air");

	air_repeating(dev_a, 0x0Bu, t_acq + PERIOD_US, 64u);

	dev_b = (uint16_t)(0x0700u | (uint16_t)(uint8_t)(lo_now + 128u));
	air_repeating(dev_b, 0x78u, t_acq + (PERIOD_US / 3u), 64u);

	/* Channel 2 names device B: Zwift re-pairing a known sensor, the case
	 * that took 18.72 s. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(2u,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(2u, dev_b, 0x78u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(2u, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(2u, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(2u));

	run_virtual_us(2000000u);

	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(2u),
		      "channel 2 named device %u and did not acquire it in 2 s, "
		      "while channel 1 tracked. Its set is sixteen sets from "
		      "where the sweep was, so the round robin alone needs "
		      "~4.2 s: the steer radiant_search_begin() pushed was not "
		      "honoured. On the bench this is an 18.7 s pairing delay "
		      "for a sensor the scan could already hear. tracked "
		      "packets on ch1: %u, reports of device %u: %u",
		      (unsigned int)dev_b, count_bcast_on(1u),
		      (unsigned int)dev_b, count_bcast_from(dev_b));

	(void)radiant_ant_channel_close(2u);
	(void)radiant_ant_channel_close(1u);
	(void)radiant_ant_channel_close(CH);
	fake_radio_advance(1000u);
	drain();

	/* Same ending as the sibling test above and for the same reason: the
	 * mock's 64-entry arm log overflows, not a firmware contract
	 * violation. */
	zassert_true(fake_radio_is_idle(), "radio not idle: %s",
		     fake_radio_busy_reason());
	for (uint32_t i = 0u; i < fake_radio_viol_count() &&
			      i < (uint32_t)FAKE_RADIO_VIOL_MAX; i++) {
		enum fake_radio_viol code = fake_radio_viol(i)->code;

		zassert_true(code == FAKE_RADIO_VIOL_LOG_FULL ||
				     code == FAKE_RADIO_VIOL_NONE,
			     "contract violation: %s",
			     fake_radio_viol_name(code));
	}
}

ZTEST(api, test_a_named_device_is_steered_to_rather_than_waited_for)
{
	api_long_match();
	test_a_named_device_is_steered_to_rather_than_waited_for_run();
}

/* The shipping short match (ADR 0022): the same scenario through one
 * wild_last search window (backend drift item 7 review). */
ZTEST(api, test_a_named_device_is_steered_to_rather_than_waited_for_short_match)
{
	zassert_true(radiant_radio_caps_get()->filter_wildcard_dev);
	test_a_named_device_is_steered_to_rather_than_waited_for_run();
}

/*
 * A pinned channel that drops to search must not wait a sweep when its first
 * post-search packet is lost.
 *
 * Measured 2026-11-03 in two Zwift captures: the FE-C trainer (#52233, pinned,
 * ~50% packet loss) went to search 11 times and came back after either
 * 0.25-0.5 s or 5.75 / 8.0 / 8.25 / 16.25 s. radiant_search_begin() steered the
 * set once; a lost packet in that one dwell left the channel to the round
 * robin, 32 x 260 ms = 8.3 s away. The master here returns just after the
 * steered dwell closes, so only a revisit can find it inside 2 s.
 */
ZTEST(api, test_a_pinned_channel_reacquires_fast_when_its_first_packet_back_is_lost)
{
	api_long_match();
	/* #52233's high byte, but a low byte in the LAST sweep set: nothing else
	 * searches while it tracks, so the round-robin cursor is still at the
	 * start, and #52233's own set (1) would be reached naturally in one
	 * window - a test that passes on the bug. */
	const uint16_t               dev = 0xCCF9u;
	const uint32_t               fec_period_us = radiant_channel_counts_to_us(8192u);
	const struct fake_radio_arm *w;
	uint8_t                      frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t                      len;
	uint32_t                     waited;
	bool                         steered;

	len = fake_radio_build_ant_frame(frame, dev, 0x11u, 5u, peer_payload);

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(1u, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(1u, dev, 0x11u, 5u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(1u, 8192u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_search_timeout_set(1u, RADIANT_CHANNEL_SEARCH_INFINITE));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(1u, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(1u));

	/* Acquire, then track twelve packets, then silence. */
	w = armed_search_window();
	(void)fake_radio_air_master(w->t_open + 1000u, fec_period_us, 12u, frame, len);
	run_virtual_us(2000000u);
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u),
		      "setup: the pinned channel did not acquire its device");

	/* Past RADIANT_CHANNEL_RX_FAIL_TO_SEARCH misses: back to the search. */
	waited = 0u;
	while (radiant_channel_state_get(1u) != RADIANT_CH_STATE_SEARCHING &&
	       waited < 20u * fec_period_us) {
		run_virtual_us(fec_period_us / 4u);
		waited += fec_period_us / 4u;
	}
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(1u),
		      "the channel never dropped to search");

	/* The first window after the drop is the steer to the device's set;
	 * the master comes back just after it closes. */
	run_virtual_us(1000u);
	w = armed_search_window();
	steered = false;
	for (uint8_t j = 0u; j < w->n_filters; j++) {
		if (w->filters[j].addr[2] == (uint8_t)(dev & 0xFFu)) {
			steered = true;
		}
	}
	zassert_true(steered, "setup: the first search window after the drop "
		     "was not the steered one");
	zassert_true(w->filters[0].addr[2] >= 0x80u,
		     "setup: the steered set should be far from the cursor");
	(void)fake_radio_air_master(w->t_close + 1000u, fec_period_us, 40u, frame, len);

	run_virtual_us(2000000u);
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u),
		      "the pinned channel missed its one steered dwell and did not "
		      "reacquire within 2 s with the master transmitting throughout: "
		      "the set was left to the round robin (~8.3 s)");

	(void)radiant_ant_channel_close(1u);
	fake_radio_air_clear();
	fake_radio_advance(1000u);
	drain();

	/* Same ending as the steered-to test above, for the same reason. */
	zassert_true(fake_radio_is_idle(), "radio not idle: %s",
		     fake_radio_busy_reason());
	for (uint32_t i = 0u; i < fake_radio_viol_count() &&
			      i < (uint32_t)FAKE_RADIO_VIOL_MAX; i++) {
		enum fake_radio_viol code = fake_radio_viol(i)->code;

		zassert_true(code == FAKE_RADIO_VIOL_LOG_FULL ||
				     code == FAKE_RADIO_VIOL_NONE,
			     "contract violation: %s",
			     fake_radio_viol_name(code));
	}
}

/*
 * A scan chunk that ends part-way through its set must keep the slot. A
 * tracked channel ends a chunk 4x/s per channel; api_sched_done() used to
 * cancel the request each time and wait for the event thread to re-post the
 * same filters, buying nothing and costing the sweep the gap. Measured on
 * nRF54L15 (1 channel @ 4 Hz) before the fix: full sweep 12.8 s vs nominal
 * 8.3 s, with nothing else competing or failing.
 *
 * Asserts the chunk is SHORT first: a chunk that ran the full dwell finishes
 * its set legitimately and must drop the slot, so without that check a pass
 * would prove nothing.
 */
ZTEST(api, test_a_scan_chunk_that_ends_mid_set_keeps_its_slot)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev_a;
	radiant_time_t               t_acq;
	uint32_t                     len;

	api_long_match();

	open_background_scan_channel();

	/* An ordinary wildcard slave. Once it acquires it demands the radio
	 * every 249.7 ms, and that is what cuts the scan's chunks short. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(1u,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(1u, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(1u, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(1u, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(1u));

	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev_a);
	t_acq = w->t_open + 1000u;
	fake_radio_advance_past_close(w->t_close);
	drain();

	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u),
		      "setup: channel 1 did not acquire");

	air_repeating(dev_a, 0x0Bu, t_acq + PERIOD_US, 32u);

	/* One pump so the tracked channel's slot is posted and visible - a
	 * scan chunk armed now ends before it. */
	run_housekeeping();

	w = armed_search_window();
	len = (uint32_t)(w->t_close - w->t_open);
	zassert_true(len < (uint32_t)RADIANT_SEARCH_DWELL_DEFAULT_US,
		     "setup: the chunk got %u us of a %u us dwell, so it "
		     "finished the set and dropping the slot would be correct - "
		     "this test cannot tell the two apart",
		     (unsigned int)len,
		     (unsigned int)RADIANT_SEARCH_DWELL_DEFAULT_US);

	/* Run the chunk out and stop. drain() delivers queued host messages
	 * but doesn't sleep, so the event thread hasn't pumped - anything in
	 * this slot now was left by the completion itself. */
	fake_radio_advance_past_close(w->t_close);
	drain();

	zassert_true(radiant_sched_pending(CH),
		     "a scan chunk ended %u us into a %u us dwell and the sweep "
		     "gave its slot back, to be re-posted by the next "
		     "housekeeping pump. The filters describe the same address "
		     "set either way - there was nothing to decide - so the "
		     "round trip is pure dead air, four times a second per "
		     "tracked channel. On hardware it costs a third of the "
		     "sweep's throughput and half the worst-case time to find a "
		     "sensor",
		     (unsigned int)len,
		     (unsigned int)RADIANT_SEARCH_DWELL_DEFAULT_US);

	(void)radiant_ant_channel_close(1u);
	(void)radiant_ant_channel_close(CH);
	fake_radio_advance(1000u);
	drain();

	zassert_true(fake_radio_is_idle(), "radio not idle: %s",
		     fake_radio_busy_reason());

	api_assert_no_viol();
}

/*
 * A background scan must still be searching long after an ordinary channel
 * would give up. Fix in search_deadline(): a scan channel with DEFAULT
 * timeouts hit the ordinary search deadline at 25 s, raised
 * RX_SEARCH_TIMEOUT, and closed itself - leaving a discovery channel that
 * could never discover anything again ("dongle stops finding sensors after
 * a while").
 *
 * 40 s is well past the 25 s default; asserting channel STATE rather than a
 * device report means a quiet bench can't pass by accident.
 */
ZTEST(api, test_a_background_scan_never_times_out)
{
	open_background_scan_channel();
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH));

	run_virtual_us(40000000u);

	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH),
		      "a channel assigned ALWAYS_SEARCH stopped searching after "
		      "40 s - state %d. \"Always search\" is the entire meaning "
		      "of the extended assignment bit",
		      (int)radiant_channel_state_get(CH));

	(void)radiant_ant_channel_close(CH);
	fake_radio_advance(1000u);
	drain();
	zassert_true(fake_radio_is_idle(), "radio not idle: %s",
		     fake_radio_busy_reason());

	api_assert_no_viol();
}

/*
 * The other side of the same coin: an ordinary wildcard slave (no extended
 * assignment) is ACQUIRE mode and must leave the search and track the first
 * match - that's how normal pairing works. Confirms the fix is a mode check,
 * not "never acquire from a search callback".
 */
ZTEST(api, test_a_plain_wildcard_slave_still_acquires_and_tracks)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev_a;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_lib_config_set((uint8_t)RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS));
	/* Only difference from the test above: the extended assignment byte. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(CH));

	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev_a);
	fake_radio_advance_past_close(w->t_close);
	drain();

	zassert_true(count_bcast_from(dev_a) >= 1u,
		     "the acquiring frame is delivered to the host, not dropped");
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "an ACQUIRE-mode wildcard slave must take the first device "
		      "it matches - state %d",
		      (int)radiant_channel_state_get(CH));

	/* And it took the device's identity with it. */
	{
		struct radiant_channel_id id;

		zassert_equal(RADIANT_CH_OK, radiant_channel_id_get(CH, &id));
		zassert_equal(dev_a, id.device_number,
			      "the channel tracked something other than what it "
			      "acquired");
	}

	end_of_test();
}

/*
 * Security review 2026-11-14, item 6. A slave searching alone acquires, and its
 * sensor's next frame, one period later, must reach the host.
 *
 * It used not to: radiant_search_end() cleared only the search record, the
 * sweep chunk (one period plus 10 ms) kept the carrier's slot, so the pump could
 * not post the tracked window. Frame 1 fell inside the chunk and was dropped
 * with no searcher, and the host saw RX_FAIL after every acquiring
 * BROADCAST_DATA. Under X_AUTH the first window was then always UNVERIFIED.
 *
 * Virtual time stands still while the test sleeps, so the event thread's pump
 * runs between the acquisition and frame 1, as on hardware, where it runs a
 * period ahead of the frame.
 */
static void open_wildcard_slave(uint8_t ch, uint8_t network, uint8_t rf);

ZTEST(api, test_a_lone_searcher_hears_its_sensors_next_frame_after_acquiring)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev;
	radiant_time_t               t_acq;
	uint8_t                      frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t                      len;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_lib_config_set((uint8_t)RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS));
	open_wildcard_slave(CH, 0u, RF_INDEX);

	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev);
	t_acq = w->t_open + 1000u;
	fake_radio_advance_to(t_acq + 500u);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "setup: the channel did not acquire");
	zassert_true(t_acq + PERIOD_US < w->t_close,
		     "setup: frame 1 must fall inside the sweep chunk, or this "
		     "test measures nothing");

	/* The event thread's pump, with virtual time frozen. */
	api_housekeep_passes();

	zassert_true(w->terminated,
		     "the sweep chunk kept listening after its only searcher "
		     "acquired: it holds the carrier's slot, so the tracked "
		     "window for frame 1 cannot be posted");

	len = fake_radio_build_ant_frame(frame, dev, 0x0Bu, 5u, peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(t_acq + PERIOD_US, frame, len),
		      "could not put frame 1 on the air");
	fake_radio_advance_to(t_acq + PERIOD_US + 5000u);
	drain();

	zassert_equal(2u, count_bcast_from(dev),
		      "frame 1, one period after the acquiring frame, did not "
		      "reach the host (%u broadcasts)",
		      (unsigned int)count_bcast_from(dev));
	zassert_equal(0u, count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL),
		      "RX_FAIL after an acquisition whose next frame was on air");

	end_of_test();
}

/*
 * The control for the test above: with a second channel still searching, the
 * sweep serves it, so the chunk carries on when the carrier acquires. Cutting
 * it there would cost the other searcher a re-arm gap (TODO follow-up).
 */
ZTEST(api, test_the_sweep_keeps_running_while_another_channel_still_searches)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev;
	uint8_t                      tracking;
	uint8_t                      other;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_lib_config_set((uint8_t)RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS));
	open_wildcard_slave(CH, 0u, RF_INDEX);
	open_wildcard_slave(1u, 0u, RF_INDEX);
	/* Both channels join the sweep before the device is aired. */
	api_housekeep_passes();

	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev);
	fake_radio_advance_to(w->t_open + 1500u);
	drain();

	if (radiant_channel_state_get(CH) == RADIANT_CH_STATE_TRACKING) {
		tracking = CH;
		other = 1u;
	} else {
		tracking = 1u;
		other = CH;
	}
	zassert_equal(RADIANT_CH_STATE_TRACKING,
		      radiant_channel_state_get(tracking),
		      "setup: neither channel acquired");
	zassert_equal(RADIANT_CH_STATE_SEARCHING,
		      radiant_channel_state_get(other),
		      "setup: the second channel left the search");

	api_housekeep_passes();

	zassert_false(w->terminated,
		      "the sweep chunk was cut while a channel still searched");
	zassert_equal(RADIANT_CH_STATE_SEARCHING,
		      radiant_channel_state_get(other),
		      "the second channel left the search");

	(void)radiant_ant_channel_close(1u);
	end_of_test();
}

/*
 * The inclusion/exclusion list is configurable on an OPEN channel, and a list
 * written there governs the search already running.
 *
 * The Android ANT stack opens a wildcard search with an empty exclusion list
 * and rewrites the list about 5 s later with the channel still searching
 * (nRF5340 DK host trace, 2026-11-11). Both 0x59 and 0x5A used to answer
 * CHANNEL_IN_WRONG_STATE on an open channel; a retail ANT USB-m accepts both
 * there.
 *
 * Inclusion list of one entry, "any heart rate monitor", written after the
 * open: a power meter answering first must be passed over and the HRM behind
 * it in the same window acquired.
 */
ZTEST(api, test_the_id_list_is_configurable_on_an_open_channel)
{
	static const uint8_t any_hrm[4] = { 0x00u, 0x00u, 0x78u, 0x00u };
	const struct fake_radio_arm *w;
	uint16_t                     dev_pwr;
	uint16_t                     dev_hrm;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_lib_config_set((uint8_t)RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	/* Android's own opening move: an empty exclusion list. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_id_list_config(CH, 0u, 1u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(CH));

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_id_list_add(CH, any_hrm, 0u),
		      "0x59 on an open channel must be accepted, as a retail "
		      "stick does");
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_id_list_config(CH, 1u, 0u),
		      "0x5A on an open channel must be accepted, as a retail "
		      "stick does; Android sends it to a searching channel");
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_LIST_ID,
		      radiant_ant_id_list_config(CH, 5u, 0u),
		      "the size bound still applies on an open channel");

	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev_pwr);
	air_device(w, 1u, 0x0600u, 0x78u, 5000u, &dev_hrm);
	fake_radio_advance_past_close(w->t_close);
	drain();

	zassert_equal(0u, count_bcast_from(dev_pwr),
		      "the power meter is not on the inclusion list written "
		      "after the open, and was delivered anyway");
	zassert_true(count_bcast_from(dev_hrm) >= 1u,
		     "the HRM is on the list and was not delivered");
	{
		struct radiant_channel_id id;

		zassert_equal(RADIANT_CH_OK, radiant_channel_id_get(CH, &id));
		zassert_equal(dev_hrm, id.device_number,
			      "the channel acquired something the list excludes");
	}

	end_of_test();
}

/*
 * A search timeout landing between radiant_channel_tick() and the pump's
 * radiant_search_end() must not strand the sweep carrier (review 2026-10-31,
 * A4-1 / O1 SF-2). The tick parks the carrier in CLOSING; if its chunk ends
 * before the pump has synced search membership, api_sched_done() used to see
 * "still a member" and re-bind a search op on a channel on_terminal() had
 * just closed. A host UNASSIGN then left api_search_slot naming a channel
 * that no longer exists, and no channel was ever swept again.
 *
 * The race is reproduced deterministically from this thread: the tick is
 * called directly, with no pump, then the chunk is run to its end.
 */
ZTEST(api, test_a_search_timeout_landing_mid_chunk_does_not_strand_the_sweep)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev_a;
	radiant_time_t               deadline;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_lib_config_set((uint8_t)RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_search_timeout_set(CH, 1u));
	/* The chunk must end MID-SET for the sweep to want to keep its slot:
	 * a chunk that runs its whole dwell completes the set and drops it
	 * legitimately. A denial credits no dwell and still counts as "ran",
	 * which is the shape an arbitrated build produces hundreds of times a
	 * sweep - and the one this test needs. */
	fake_radio_force_terminal_repeat(RADIANT_RADIO_STATUS_DENIED, 1u);
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(CH));

	w = armed_search_window();
	zassert_true(radiant_sched_pending(CH), "setup: CH carries no scan chunk");

	/* The tick's half of api_housekeep(), and nothing after it. */
	deadline = radiant_channel_search_deadline(CH);
	zassert_not_equal(RADIANT_TIME_NEVER, deadline,
			  "setup: a 2.5 s search timeout produced no deadline");
	zassert_equal(1u, radiant_channel_tick(deadline),
		      "setup: the tick did not time the channel out");

	/* The chunk ends (denied) while CH is CLOSING and still a member. */
	fake_radio_advance_to(w->t_open + 1u);
	zassert_true(w->terminated, "setup: the denied chunk did not end");
	zassert_equal(RADIANT_RADIO_STATUS_DENIED, w->terminal_status,
		      "setup: the chunk ended %d, not DENIED",
		      (int)w->terminal_status);
	drain();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_CHANNEL_CLOSED),
		      "setup: the timed-out channel did not close exactly once");

	/* What Zwift does with a CHANNEL_CLOSED. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_unassign(CH));

	/* A fresh wildcard slave on another channel must be swept. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(1u,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(1u, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(1u, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(1u, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(1u));

	zassert_true(radiant_sched_pending(1u),
		     "a new searching channel got no sweep window: the closed "
		     "channel's carrier slot was stranded, so discovery has "
		     "stopped for the rest of the session");

	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev_a);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u),
		      "the swept channel did not acquire - state %d",
		      (int)radiant_channel_state_get(1u));

	(void)radiant_ant_channel_close(1u);
	fake_radio_advance(1000u);
	drain();
	zassert_true(fake_radio_is_idle(), "radio not idle: %s",
		     fake_radio_busy_reason());

	api_assert_no_viol();
}

/*
 * A channel that has left SEARCHING is not offered a frame (security review
 * 2026-11-22, Low). A timed-out channel stays a member of the sweep until the
 * next pump ends its record, and so does a closed one until the close path
 * reaches radiant_search_end(). A frame in that gap used to go to it: the
 * broadcast followed the close, and the frame's one ACQUIRE claim was spent
 * on a dead channel while a live searcher behind it got nothing.
 * api_search_permit() now refuses any channel that is not SEARCHING.
 *
 * CH times out with the tick's half of api_housekeep() and nothing after it
 * (as test_a_search_timeout_landing_mid_chunk_does_not_strand_the_sweep does),
 * so it is CLOSING and still a member; channel 1 is searching behind it.
 */
ZTEST(api, test_a_channel_that_left_searching_is_not_offered_a_frame)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev;
	radiant_time_t               deadline;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_lib_config_set((uint8_t)RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_search_timeout_set(CH, 1u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_open(CH));
	/* Channel 1 keeps the default 25 s search timeout. */
	open_wildcard_slave(1u, 0u, RF_INDEX);
	/* Both channels join the sweep before anything is aired. */
	api_housekeep_passes();

	w = armed_search_window();

	deadline = radiant_channel_search_deadline(CH);
	zassert_not_equal(RADIANT_TIME_NEVER, deadline,
			  "setup: a 2.5 s search timeout produced no deadline");
	zassert_equal(1u, radiant_channel_tick(deadline),
		      "setup: the tick did not time out CH alone");
	zassert_not_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH),
			  "setup: CH is still SEARCHING after its timeout");
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(1u),
		      "setup: channel 1 left the search");

	/* One device, heard in the chunk while CH is still a member. */
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev);
	fake_radio_advance_to(w->t_open + 1500u);
	drain();

	zassert_equal(0u, count_bcast_on(CH),
		      "a channel that had left SEARCHING was offered the frame "
		      "and sent it to the host");
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u),
		      "the frame's ACQUIRE claim was spent on the timed-out "
		      "channel: the live searcher stayed in state %d",
		      (int)radiant_channel_state_get(1u));
	zassert_equal(1u, count_bcast_on(1u),
		      "the acquiring frame did not reach the host on channel 1");

	/* Let the chunk run out, so CH's close completes, then clean up. */
	fake_radio_advance_past_close(w->t_close);
	drain();
	(void)radiant_ant_channel_close(1u);
	fake_radio_advance(1000u);
	drain();
	end_of_test();
}

/*
 * A burst submitted on the sweep's carrier must not strand the sweep (bench
 * 2026-12-21, b5_s1g: the dongle's fan channel dropped to search while the
 * fan rebooted, the fan sink kept sending bursts on it, and every searching
 * channel went deaf for the rest of the session). The engine's transmit
 * replaces the carrier's scan chunk in the scheduler, which tells the
 * reposting channel nothing, so the sweep's hold on that slot was never
 * released: the pump refused every later sweep ("one sweep at a time") and
 * no channel that dropped to search ever reacquired.
 */
ZTEST(api, test_a_burst_on_the_sweep_carrier_does_not_strand_the_sweep)
{
	uint8_t blk[8] = { 0xC1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u };

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_open(CH));
	(void)armed_search_window();
	zassert_true(radiant_sched_pending(CH), "setup: CH carries no scan chunk");

	/* What the fan sink does to a channel that has dropped to search. */
	zassert_ok(radiant_ant_burst_tx(CH, 8u, blk,
					RADIANT_ANT_BURST_SEGMENT_START |
						RADIANT_ANT_BURST_SEGMENT_END));
	/* Nobody answers: the transfer runs out and ends. */
	fake_radio_advance(2000000u);
	drain();
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH),
		      "setup: CH left the search (state %d)",
		      (int)radiant_channel_state_get(CH));
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "setup: the burst did not fail exactly once in 2 s");

	/* A second searching channel, and the pass its open runs. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(1u,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(1u, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(1u, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(1u, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_open(1u));

	zassert_true(radiant_sched_pending(CH) || radiant_sched_pending(1u),
		     "no searching channel got a sweep window after a burst "
		     "took the carrier's slot: the sweep's hold was stranded, "
		     "so discovery has stopped for the rest of the session");
	(void)armed_search_window();

	(void)radiant_ant_channel_close(1u);
	end_of_test();
}

/*
 * SET_NETWORK_KEY(0) re-sent while the last carrier's chunk is still live
 * (review 2026-10-31, A4b-1 / O1 SF-4). With no searchers left - the carrier's
 * own channel has just acquired - the key install used to re-initialise the
 * search and forget api_search_slot, orphaning the chunk's continuous request
 * in the channel's scheduler slot. The pump then never posted the channel's
 * tracked windows, and a sensor that had just acquired went silent.
 */
ZTEST(api, test_a_key_resent_while_the_last_carrier_chunk_runs_does_not_orphan_it)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev_a;
	uint8_t                      frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t                      len;
	radiant_time_t               t_frame;
	uint32_t                     before;
	uint32_t                     a0;
	uint32_t                     q;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_lib_config_set((uint8_t)RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(CH));

	/* Acquire inside the chunk, and stop while the chunk is still live. */
	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev_a);
	t_frame = w->t_open + 1000u;
	fake_radio_advance_to(t_frame + 1000u);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "setup: the channel did not acquire inside the chunk");
	zassert_false(w->terminated,
		      "setup: the chunk ended with the acquisition, so no "
		      "carrier is live for the key to orphan");

	/* What a host re-sending its keys does, mid-chunk. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));

	before = count_bcast_on(CH);
	len = fake_radio_build_ant_frame(frame, dev_a, 0x0Bu, 5u, peer_payload);
	(void)fake_radio_air_master(t_frame + PERIOD_US, PERIOD_US, 3u, frame,
				    len);
	a0 = fake_radio_arm_count();
	run_virtual_us(3u * PERIOD_US + 10000u);

	/*
	 * THE SCHEDULE, NOT ONLY THE OUTCOME. With no searcher left nothing may
	 * re-arm a scan chunk; before the fix the orphaned continuous request
	 * did, from CH's own slot, at the end of the chunk. In this harness
	 * fake_radio happens to refuse that re-arm (EINVAL), which retires the
	 * request and lets tracking resume - so the broadcast count below
	 * passes either way here, and only the attempted re-arm shows the
	 * orphan. Whether real silicon refuses it too is not something this
	 * suite can say.
	 */
	for (q = a0; q < fake_radio_arm_count(); q++) {
		const struct fake_radio_arm *x = fake_radio_arm(q);

		zassert_false(x != NULL && x->kind == FAKE_RADIO_ARM_RX &&
			      x->n_filters >= 2u,
			      "arm %u: a scan chunk (%u filters, rc %d) was "
			      "re-armed after the key install with no channel "
			      "searching - the carrier's continuous request was "
			      "orphaned in CH's slot", (unsigned)q,
			      (unsigned)x->n_filters, x->rc);
	}

	zassert_true(count_bcast_on(CH) >= before + 2u,
		     "a channel that acquired just before a key install was "
		     "never tracked: %u broadcasts in three periods",
		     (unsigned int)(count_bcast_on(CH) - before));

	end_of_test();
}

/*
 * The FIRST key install landing while the last carrier's chunk runs. The
 * deferral the test above pins is free for a re-sent key - same address - but
 * before any key the sweep runs on the public address, and a deferred
 * install that nothing applied later left it there until the next reset: no
 * wildcard channel acquired an ANT+ device again. A host that opens a channel
 * before installing its key is out of sequence, but the key it then gives
 * must still reach the sweep.
 */
ZTEST(api, test_a_first_key_deferred_by_a_live_chunk_still_reaches_the_sweep)
{
	const struct fake_radio_arm *w;
	uint8_t                      frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t                      len;
	uint16_t                     dev;

	api_long_match();

	/* No key yet. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_lib_config_set((uint8_t)RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(CH));

	w = armed_search_window();
	zassert_true(w->filters[0].addr[0] == RADIANT_NET_ADDR_PUBLIC_0 &&
		     w->filters[0].addr[1] == RADIANT_NET_ADDR_PUBLIC_1,
		     "setup: a keyless sweep did not run on the public address "
		     "(%02x %02x)", w->filters[0].addr[0], w->filters[0].addr[1]);

	/* Acquire inside the chunk on that public address, so the chunk stays
	 * live with no searcher left - the state the deferral fires in. */
	dev = (uint16_t)(0x0500u | w->filters[0].addr[2]);
	len = fake_radio_build_ant_frame(frame, dev, 0x0Bu, 5u, peer_payload);
	frame[0] = w->filters[0].addr[0];
	frame[1] = w->filters[0].addr[1];
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(w->t_open + 1000u, frame, len));
	fake_radio_advance_to(w->t_open + 2000u);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "setup: the channel did not acquire inside the chunk");
	zassert_false(w->terminated,
		      "setup: the chunk ended with the acquisition, so nothing "
		      "deferred the key");

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));

	/* The carrier goes, then a fresh wildcard slave needs the sweep. */
	(void)radiant_ant_channel_close(CH);
	fake_radio_advance(1000u);
	drain();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(1u,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(1u, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(1u, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(1u, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(1u));

	w = armed_search_window();
	zassert_true(w->filters[0].addr[0] == 0xA6u &&
		     w->filters[0].addr[1] == 0xC5u,
		     "the sweep is still on %02x %02x after the ANT+ key was "
		     "installed: the deferred re-init was never applied",
		     w->filters[0].addr[0], w->filters[0].addr[1]);

	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u),
		      "a real ANT+ device was not acquired - state %d",
		      (int)radiant_channel_state_get(1u));

	(void)radiant_ant_channel_close(1u);
	fake_radio_advance(1000u);
	drain();
	end_of_test();
}

/* A wildcard ANT+ slave on `network` and `rf`, opened. */
static void open_wildcard_slave(uint8_t ch, uint8_t network, uint8_t rf)
{
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(ch, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  network, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(ch, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(ch, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(ch, rf));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(ch));
}

/*
 * Release review 1a. A host that installs the ANT+ key on network 1 only used
 * to leave the sweep on network 0's all-zero address: a wildcard slave on
 * network 1 searched forever and found nothing, with no error anywhere. The
 * first valid key of any network must reach the sweep.
 */
ZTEST(api, test_a_key_on_network_1_only_moves_the_sweep_to_the_ant_plus_address)
{
	const struct fake_radio_arm *w;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, ant_plus_key));
	open_wildcard_slave(CH, 1u, (uint8_t)RF_INDEX);

	w = armed_search_window();
	zassert_true(w->filters[0].addr[0] == 0xA6u && w->filters[0].addr[1] == 0xC5u,
		     "the sweep is on %02x %02x after the key went to network 1 "
		     "only: it still searches network 0's unkeyed address",
		     w->filters[0].addr[0], w->filters[0].addr[1]);

	end_of_test();
}

/*
 * Review 2026-11-09: the first key installed while a channel searches. The
 * install used to re-initialise the sweep only with nobody searching, and
 * recorded nothing otherwise; the next install of the same key was then no
 * longer "first", so the sweep stayed on the all-zero address until reset.
 * Any host that keys after opening (a second app on a shared Android stack)
 * found nothing.
 */

/* The live sweep window, once one is armed with the given address and RF,
 * within `limit_us` of virtual time; NULL if none ever was. */
static const struct fake_radio_arm *sweep_window_on(uint8_t a0, uint8_t a1,
						    uint8_t rf,
						    uint32_t limit_us)
{
	uint32_t waited = 0u;

	for (;;) {
		const struct fake_radio_arm *w = last_arm_of(FAKE_RADIO_ARM_RX);

		if (w != NULL && !w->terminated && w->n_filters >= 2u &&
		    w->filters[0].addr[0] == a0 && w->filters[0].addr[1] == a1 &&
		    w->rf_index == rf) {
			return w;
		}
		if (waited >= limit_us) {
			return NULL;
		}
		run_virtual_us(10000u);
		waited += 10000u;
	}
}

static void expect_mid_search_key_reaches_the_sweep(uint8_t network)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev;

	open_wildcard_slave(CH, network, (uint8_t)RF_INDEX);
	w = armed_search_window();
	zassert_true(w->filters[0].addr[0] == RADIANT_NET_ADDR_PUBLIC_0 &&
		     w->filters[0].addr[1] == RADIANT_NET_ADDR_PUBLIC_1,
		     "setup: a keyless sweep did not run on the public address "
		     "(%02x %02x)", w->filters[0].addr[0], w->filters[0].addr[1]);
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH));

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(network, ant_plus_key));

	w = sweep_window_on(0xA6u, 0xC5u, (uint8_t)RF_INDEX, 2000000u);
	zassert_not_null(w, "network %u: the sweep never left the public address "
			 "after the ANT+ key was installed mid-search",
			 (unsigned int)network);

	/* sweep_window_on() steps time, so the window may be part-way
	 * through: air the device ahead of now, not ahead of t_open. */
	{
		radiant_time_t now = radiant_radio_now();
		uint32_t at = (uint32_t)((now > w->t_open ? now - w->t_open : 0u) +
					 1000u);

		zassert_true(w->t_open + at + 1000u < w->t_close,
			     "setup: too little of the window is left to air in");
		air_device(w, 0u, 0x0500u, 0x0Bu, at, &dev);
	}
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "network %u: a real ANT+ device was not acquired - state %d",
		      (unsigned int)network, (int)radiant_channel_state_get(CH));
}

ZTEST(api, test_a_first_key_on_network_1_installed_mid_search_reaches_the_sweep)
{
	api_long_match();
	expect_mid_search_key_reaches_the_sweep(1u);
	end_of_test();
}

ZTEST(api, test_a_first_key_on_network_0_installed_mid_search_reaches_the_sweep)
{
	api_long_match();
	expect_mid_search_key_reaches_the_sweep(0u);
	end_of_test();
}

/* After the mid-search install, a re-sent key and a fresh channel keep the
 * ANT+ sweep: the re-send is a no-op, not a step back. */
ZTEST(api, test_closing_and_retrying_the_key_keeps_the_ant_plus_sweep)
{
	const struct fake_radio_arm *w;

	api_long_match();

	expect_mid_search_key_reaches_the_sweep(1u);
	(void)radiant_ant_channel_close(CH);
	fake_radio_advance(1000u);
	drain();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, ant_plus_key));
	open_wildcard_slave(1u, 1u, (uint8_t)RF_INDEX);
	w = armed_search_window();
	zassert_true(w->filters[0].addr[0] == 0xA6u && w->filters[0].addr[1] == 0xC5u,
		     "the sweep is on %02x %02x after a re-sent key",
		     w->filters[0].addr[0], w->filters[0].addr[1]);

	(void)radiant_ant_channel_close(1u);
	fake_radio_advance(1000u);
	drain();
	end_of_test();
}

/* A slave on 66 opened before any network had a key is on the public network
 * (5B 25) and the sweep follows it to 66. Once the ANT+ key arrives on its
 * network the channel is keyed and must declare 66 on A6 C5, or it never
 * hears its master. */
ZTEST(api, test_a_slave_keyed_mid_search_declares_its_frequency)
{
	const struct fake_radio_arm *w;

	api_long_match();

	open_wildcard_slave(CH, 1u, 66u);
	w = sweep_window_on(RADIANT_NET_ADDR_PUBLIC_0, RADIANT_NET_ADDR_PUBLIC_1, 66u, 2000000u);
	zassert_not_null(w, "setup: an unkeyed slave on 66 did not search 5b 25 on 66");

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, ant_plus_key));

	w = sweep_window_on(0xA6u, 0xC5u, 66u, 2000000u);
	zassert_not_null(w, "the slave keyed mid-search never moved the sweep "
			 "to its RF 66");
	end_of_test();
}

/* Network 0 keeps precedence: a key on network 1 first, then network 0, leaves
 * the sweep on the ANT+ address either way (both are the same key here, so the
 * assertion is that the second install does not break it). */
ZTEST(api, test_the_sweep_stays_on_the_ant_plus_address_when_both_networks_are_keyed)
{
	const struct fake_radio_arm *w;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	open_wildcard_slave(CH, 0u, (uint8_t)RF_INDEX);

	w = armed_search_window();
	zassert_true(w->filters[0].addr[0] == 0xA6u && w->filters[0].addr[1] == 0xC5u);

	end_of_test();
}

/*
 * Release review 1b. A slave on another frequency used to search on 57 and
 * could never acquire a master on its own. The sweep follows its searchers.
 */
static void test_a_slave_off_57_moves_the_sweep_to_its_frequency_run(void)
{
	const struct fake_radio_arm *w;

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	open_wildcard_slave(CH, 0u, 66u);

	w = armed_search_window();
	zassert_equal(66u, w->rf_index,
		      "the sweep was armed on RF %u for a slave on 66",
		      (unsigned int)w->rf_index);

	end_of_test();
}

ZTEST(api, test_a_slave_off_57_moves_the_sweep_to_its_frequency)
{
	api_long_match();
	test_a_slave_off_57_moves_the_sweep_to_its_frequency_run();
}

/* The shipping short match (ADR 0022): the same scenario through one
 * wild_last search window (backend drift item 7 review). */
ZTEST(api, test_a_slave_off_57_moves_the_sweep_to_its_frequency_short_match)
{
	zassert_true(radiant_radio_caps_get()->filter_wildcard_dev);
	test_a_slave_off_57_moves_the_sweep_to_its_frequency_run();
}

/* An all-57 session still sweeps 57, so nothing in the line above is a
 * default that moved. */
ZTEST(api, test_a_slave_on_57_still_sweeps_57)
{
	const struct fake_radio_arm *w;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	open_wildcard_slave(CH, 0u, (uint8_t)RF_INDEX);

	w = armed_search_window();
	zassert_equal((uint8_t)RF_INDEX, w->rf_index);

	end_of_test();
}

/*
 * Zwift's keyless background scans, in the order its capture sets them up
 * (captures/zwift-20261018: key on network 0 only, then channel 0 assigned to
 * network 2 with ALWAYS_SEARCH, wildcard ID, RF 71; network 1 scans sit on RF
 * 53 in captures/zwift-20260818 and -20260820, where that assign was accepted).
 * Such a channel's own frequency says nothing about where ANT+ devices
 * are - the sweep hears only the ANT+ address - so it must neither move the
 * sweep nor be refused what the sweep hears on 57.
 */
static void open_keyless_slave(uint8_t ch, uint8_t network, uint8_t rf,
			       uint8_t ext_assign)
{
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_lib_config_set((uint8_t)RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(ch, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  network, ext_assign));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(ch, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(ch, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(ch, rf));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(ch));
}

static void open_keyless_scan(uint8_t ch, uint8_t network, uint8_t rf)
{
	open_keyless_slave(ch, network, rf,
			   (uint8_t)RADIANT_WIRE_EXT_PARAM_ALWAYS_SEARCH);
}

/* (a) The sweep stays on 57. */
ZTEST(api, test_a_keyless_scan_on_rf_71_leaves_the_sweep_on_57)
{
	const struct fake_radio_arm *w;

	api_long_match();

	open_keyless_scan(CH, 2u, 71u);
	w = armed_search_window();
	zassert_equal((uint8_t)RF_INDEX, w->rf_index,
		      "a keyless scan on RF 71 pulled the sweep to RF %u",
		      (unsigned int)w->rf_index);
	end_of_test();
}

/* (b) ...and the scan is still handed a device heard there. */
ZTEST(api, test_a_keyless_scan_on_rf_71_is_still_offered_a_device_heard_on_57)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev;

	api_long_match();

	open_keyless_scan(CH, 2u, 71u);
	w = armed_search_window();
	/* fake_radio does not model frequency, so the frequency the window was
	 * armed on is what makes this "a frame heard on 57". */
	zassert_equal((uint8_t)RF_INDEX, w->rf_index,
		      "setup: the sweep is not on 57 (RF %u)",
		      (unsigned int)w->rf_index);
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_true(count_bcast_from(dev) >= 1u,
		     "the keyless scan was not offered #%u, heard on 57",
		     (unsigned int)dev);
	end_of_test();
}

/* (c) Network 1, RF 53. */
ZTEST(api, test_a_keyless_scan_on_rf_53_leaves_the_sweep_on_57_and_hears_it)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev;

	api_long_match();

	open_keyless_scan(CH, 1u, 53u);
	w = armed_search_window();
	zassert_equal((uint8_t)RF_INDEX, w->rf_index,
		      "a keyless scan on RF 53 pulled the sweep to RF %u",
		      (unsigned int)w->rf_index);
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_true(count_bcast_from(dev) >= 1u,
		     "the RF 53 scan was not offered #%u, heard on 57",
		     (unsigned int)dev);
	end_of_test();
}

/* ---------------------------------------------------------------------------
 * ADR 0029: RadiANT-native network addresses
 * ---------------------------------------------------------------------------
 */

/* Zwift's two non-ANT+ keys (archive/host-api/2026-08-10-zwift-session-
 * decoded.txt) and two more. */
static const uint8_t zwift_net1_key[8] = { 0xE8, 0xE4, 0x32, 0x68, 0x1D, 0x56, 0x47, 0xC5 };
static const uint8_t zero_key[8];
static const uint8_t key_1122[8] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 };
static const uint8_t key_one[8] = { 0, 0, 0, 0, 0, 0, 0, 0x01 };

/* FROZEN VECTORS. A change here splits every private network in the field:
 * do not "fix" a vector, fix the code. key_one's seed 0 gives B9 3F, a run of
 * six ones on air, so it exercises the re-seed. */
ZTEST(api, test_the_native_address_matches_its_frozen_vectors)
{
	static const struct {
		const uint8_t *key;
		uint8_t a0, a1;
	} v[] = {
		{ zwift_net1_key, 0x72u, 0x18u },
		{ zero_key, 0xA9u, 0x1Eu },
		{ key_1122, 0xC5u, 0x95u },
		{ key_one, 0x52u, 0x1Cu },
	};
	static const uint8_t b93f[2] = { 0xB9u, 0x3Fu };

	for (size_t i = 0u; i < ARRAY_SIZE(v); i++) {
		uint8_t out[RADIANT_NET_ADDR_LEN] = { 0u };

		radiant_net_addr_native(v[i].key, out);
		zassert_true(out[0] == v[i].a0 && out[1] == v[i].a1,
			     "vector %u: %02X %02X, frozen %02X %02X", (unsigned int)i,
			     out[0], out[1], v[i].a0, v[i].a1);
	}
	zassert_true(radiant_net_addr_reserved(b93f), "B9 3F must need a re-seed");
	/* The fallback is its own constant, so no vector above can be it. */
	zassert_false(v[1].a0 == RADIANT_NET_ADDR_NATIVE_FALLBACK_0 &&
		      v[1].a1 == RADIANT_NET_ADDR_NATIVE_FALLBACK_1);
}

/* The reserved rule, checked from both sides. */
ZTEST(api, test_the_native_address_is_never_reserved)
{
	static const uint8_t reserved[][2] = {
		{ 0xA6u, 0xC5u }, { 0x00u, 0x00u }, { 0xFFu, 0xFFu },
		{ 0xA6u, 0xC4u },              /* one bit from ANT+ */
		{ 0x5Bu, 0x25u }, { 0x3Bu, 0xA3u }, /* public, ANT-FS */
		{ 0x5Bu, 0x24u }, { 0x3Bu, 0xA0u }, /* bits from those */
		{ 0x55u, 0x55u },              /* preamble-like: 15 transitions */
		{ 0x0Fu, 0xF0u },              /* two transitions */
	};
	uint8_t first[RADIANT_NET_ADDR_LEN];
	unsigned int same = 0u;

	for (size_t i = 0u; i < ARRAY_SIZE(reserved); i++) {
		zassert_true(radiant_net_addr_reserved(reserved[i]), "entry %u",
			     (unsigned int)i);
	}

	radiant_net_addr_native(ant_plus_key, first);
	for (uint32_t i = 0u; i < 4096u; i++) {
		uint8_t key[8] = { 0u };
		uint8_t out[RADIANT_NET_ADDR_LEN];
		uint8_t again[RADIANT_NET_ADDR_LEN];

		key[0] = (uint8_t)i;
		key[3] = (uint8_t)(i >> 8);
		key[7] = 0x5Au;
		radiant_net_addr_native(key, out);
		radiant_net_addr_native(key, again);
		zassert_mem_equal(out, again, 2u, "not deterministic");
		zassert_false(radiant_net_addr_reserved(out), "key %u -> %02X %02X",
			      (unsigned int)i, out[0], out[1]);
		zassert_false(out[0] == 0xA6u && out[1] == 0xC5u);
		zassert_false(out[0] == 0x5Bu && out[1] == 0x25u);
		zassert_false(out[0] == 0x3Bu && out[1] == 0xA3u);
		if (memcmp(out, first, 2u) == 0) {
			same++;
		}
	}
	/* Two bytes collide sometimes; a function that ignored the key would
	 * collide every time. */
	zassert_true(same < 16u, "%u of 4096 keys share one address", same);
}

/* Zwift's startup: ANT+ on 0, its own key on 1, zeros on 2 - all accepted, and
 * only the first moves the sweep's address, so only it re-initialises the
 * sweep (losing its phase and seen cache). Only Zwift's own key is native:
 * zeros leave network 2 on the public network. */
ZTEST(api, test_zwifts_three_keys_are_accepted_and_reinit_the_sweep_once)
{
	uint32_t r0 = radiant_api_stats_get()->search_reinits;
	uint32_t n0 = radiant_api_stats_get()->native_keys;

	/* The fixture starts with no key anywhere, so the ANT+ key on network 0
	 * moves the sweep off the public address: the one re-init. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal(r0 + 1u, radiant_api_stats_get()->search_reinits,
		      "the first network-0 key did not re-initialise the sweep");
	r0++;
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, zwift_net1_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(2u, zero_key));
	zassert_equal(r0, radiant_api_stats_get()->search_reinits,
		      "a key on network 1 or 2 re-initialised the ANT+ sweep");
	/* Re-sending a key changes nothing either. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal(r0, radiant_api_stats_get()->search_reinits);
	zassert_equal(n0 + 1u, radiant_api_stats_get()->native_keys);

	api_assert_no_viol();
}

/*
 * The published keys with measured addresses (docs/ant-radio-link.md,
 * 2026-12-09): the public network key -> 5B 25, ANT-FS -> 3B A3, and the
 * all-zero key, which a Garmin USB-m does not accept, stays on 5B 25. None of
 * them is native, and the sweep hears the real address.
 */
ZTEST(api, test_the_published_keys_map_to_their_measured_addresses)
{
	static const uint8_t public_key[8] = { 0xE8, 0xE4, 0x21, 0x3B, 0x55, 0x7A, 0x67, 0xC1 };
	static const uint8_t antfs_key[8] = { 0xA8, 0xA4, 0x23, 0xB9, 0xF5, 0x5E, 0x63, 0xC1 };
	const struct fake_radio_arm *w;
	uint32_t n0 = radiant_api_stats_get()->native_keys;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, antfs_key));
	open_wildcard_slave(CH, 1u, (uint8_t)RF_INDEX);
	w = armed_search_window();
	zassert_true(w->filters[0].addr[0] == 0x3Bu && w->filters[0].addr[1] == 0xA3u,
		     "ANT-FS sweep on %02x %02x, want 3b a3",
		     w->filters[0].addr[0], w->filters[0].addr[1]);

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, public_key));
	w = sweep_window_on(0x5Bu, 0x25u, (uint8_t)RF_INDEX, 2000000u);
	zassert_not_null(w, "the public key never moved the sweep to 5b 25");

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, antfs_key));
	w = sweep_window_on(0x3Bu, 0xA3u, (uint8_t)RF_INDEX, 2000000u);
	zassert_not_null(w, "re-keying to ANT-FS never moved the sweep back");
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, zero_key));
	w = sweep_window_on(0x5Bu, 0x25u, (uint8_t)RF_INDEX, 2000000u);
	zassert_not_null(w, "the zero key did not leave the network on 5b 25");

	zassert_equal(n0, radiant_api_stats_get()->native_keys,
		      "a published key was counted as native");

	end_of_test();
}

/*
 * No key anywhere: network 0 is the public network (Rev 5.1 sec 5.2.5), so a
 * plain slave on it at RF 66 searches 5B 25 on 66. Found on air 2026-12-09: a
 * keyless channel declared no RF, the sweep stayed on 57, and an unkeyed
 * Garmin master on 66 was never acquired.
 */
ZTEST(api, test_an_unkeyed_slave_searches_the_public_network_on_its_own_rf)
{
	const struct fake_radio_arm *w;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
						 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, 66u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(CH));

	w = sweep_window_on(RADIANT_NET_ADDR_PUBLIC_0, RADIANT_NET_ADDR_PUBLIC_1, 66u, 2000000u);
	zassert_not_null(w, "an unkeyed slave on RF 66 never moved the sweep to 5b 25 on 66");

	end_of_test();
}

/*
 * ...and the first key anywhere ends that: the same unkeyed search, opened
 * before the key, must stop steering the sweep to 66, as it would have had it
 * opened after. The public key on network 1 is the hard case: it maps to the
 * 5B 25 the sweep already hears, so no re-init re-begins the search, and the
 * key's own network has no channel to refresh (review 2026-12-10).
 */
ZTEST(api, test_the_first_key_stops_an_unkeyed_search_steering_the_sweep)
{
	static const uint8_t public_key[8] = { 0xE8, 0xE4, 0x21, 0x3B, 0x55, 0x7A, 0x67, 0xC1 };
	const struct fake_radio_arm *w;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
						 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, 66u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(CH));
	w = sweep_window_on(RADIANT_NET_ADDR_PUBLIC_0, RADIANT_NET_ADDR_PUBLIC_1, 66u, 2000000u);
	zassert_not_null(w, "setup: an unkeyed slave on RF 66 did not search 5b 25 on 66");

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, public_key));
	w = sweep_window_on(RADIANT_NET_ADDR_PUBLIC_0, RADIANT_NET_ADDR_PUBLIC_1,
			    (uint8_t)RF_INDEX, 2000000u);
	zassert_not_null(w, "after the first key the unkeyed search still held "
			 "the sweep on RF 66");

	end_of_test();
}

/* A private key on network 1 alone: the sweep hears its native address, and a
 * re-key with another key moves it (the second key takes effect). */
ZTEST(api, test_a_rekey_with_another_key_moves_the_address)
{
	const struct fake_radio_arm *w;
	uint8_t a1[RADIANT_NET_ADDR_LEN];
	uint8_t a2[RADIANT_NET_ADDR_LEN];

	api_long_match();

	radiant_net_addr_native(zwift_net1_key, a1);
	radiant_net_addr_native(key_1122, a2);
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, zwift_net1_key));
	open_wildcard_slave(CH, 1u, (uint8_t)RF_INDEX);
	w = armed_search_window();
	zassert_true(w->filters[0].addr[0] == a1[0] && w->filters[0].addr[1] == a1[1],
		     "sweep on %02x %02x, want the native %02x %02x",
		     w->filters[0].addr[0], w->filters[0].addr[1], a1[0], a1[1]);

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, key_1122));
	w = sweep_window_on(a2[0], a2[1], (uint8_t)RF_INDEX, 2000000u);
	zassert_not_null(w, "the re-key never reached the sweep");

	end_of_test();
}

/* ANT+ on 0 and a private key on 1: a slave on network 1 at RF 66 is on an
 * address the sweep does not hear, so it must not drag the ANT+ sweep to 66.
 * (The same slave keyed with the ANT+ key does move it:
 * test_a_slave_keyed_mid_search_declares_its_frequency.) */
#if !defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
ZTEST(api, test_a_private_network_channel_does_not_declare_rf_to_the_ant_plus_sweep)
{
	const struct fake_radio_arm *w;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, key_1122));
	open_wildcard_slave(CH, 1u, 66u);

	w = armed_search_window();
	zassert_true(w->filters[0].addr[0] == 0xA6u && w->filters[0].addr[1] == 0xC5u);
	zassert_equal((uint8_t)RF_INDEX, w->rf_index,
		      "a private-network slave on 66 pulled the ANT+ sweep to RF %u",
		      (unsigned int)w->rf_index);
	/* ...and it stays put for a while, not just on the first window. */
	zassert_is_null(sweep_window_on(0xA6u, 0xC5u, 66u, 1000000u));

	end_of_test();
}

/* The sweep is on ANT+; an ACQUIRE slave on private network 1 must not take
 * the ANT+ device it hears, which it would then track on its own address and
 * lose at once. It stays searching. */
ZTEST(api, test_a_private_network_acquire_does_not_take_an_ant_plus_device)
{
	const struct fake_radio_arm *w;
	uint16_t dev;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, key_1122));
	open_wildcard_slave(CH, 1u, (uint8_t)RF_INDEX);

	w = armed_search_window();
	zassert_true(w->filters[0].addr[0] == 0xA6u && w->filters[0].addr[1] == 0xC5u);
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH),
		      "the network-1 slave took ANT+ device #%u", (unsigned int)dev);
	end_of_test();
}

/* Zwift's real startup keys networks 1 and 2 (now accepted) and keeps
 * background scans on them: such a scan is still offered what the ANT+ sweep
 * hears, exactly as when those networks were keyless. */
ZTEST(api, test_a_keyed_private_scan_still_hears_the_ant_plus_sweep)
{
	const struct fake_radio_arm *w;
	uint16_t dev;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, zwift_net1_key));
	open_keyless_scan(CH, 1u, 53u); /* keys network 0 with ANT+ first */
	w = armed_search_window();
	zassert_equal((uint8_t)RF_INDEX, w->rf_index);
	zassert_true(w->filters[0].addr[0] == 0xA6u && w->filters[0].addr[1] == 0xC5u);
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_true(count_bcast_from(dev) >= 1u,
		     "the keyed network-1 scan was not offered #%u",
		     (unsigned int)dev);
	end_of_test();
}

#else /* CONFIG_RADIANT_SEARCH_MULTI_ADDR */

/* With the option on, the same mixed setup sweeps both addresses: a wildcard
 * slave on ANT+ network 0 and one on private network 1 (both RF 57). The
 * private master is found on its own address and only by the channel on that
 * network; the ANT+ slave keeps searching. */
ZTEST(api, test_multi_addr_finds_a_private_master_beside_an_ant_plus_search)
{
	const struct fake_radio_arm *w;
	uint8_t k[RADIANT_NET_ADDR_LEN];
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;
	uint16_t dev;
	radiant_time_t now;

	api_long_match();

	radiant_net_addr_native(key_1122, k);
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(1u, key_1122));
	open_wildcard_slave(CH, 0u, (uint8_t)RF_INDEX);
	open_wildcard_slave(1u, 1u, (uint8_t)RF_INDEX);

	zassert_not_null(sweep_window_on(0xA6u, 0xC5u, (uint8_t)RF_INDEX, 2000000u),
			 "the ANT+ address dropped out of the sweep");
	w = sweep_window_on(k[0], k[1], (uint8_t)RF_INDEX, 2000000u);
	zassert_not_null(w, "the private address never got a sweep window");

	now = radiant_radio_now();
	dev = (uint16_t)(0x0700u | w->filters[0].addr[2]);
	len = fake_radio_build_ant_frame(frame, dev, 0x0Bu, 5u, peer_payload);
	frame[0] = k[0];
	frame[1] = k[1];
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame((now > w->t_open ? now : w->t_open) + 1000u,
					   frame, len));
	fake_radio_advance_past_close(w->t_close);
	drain();

	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u),
		      "the private-network slave did not acquire its master (%d)",
		      (int)radiant_channel_state_get(1u));
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH),
		      "the ANT+ slave took a device heard on the private address");

	(void)radiant_ant_channel_close(1u);
	fake_radio_advance(1000u);
	drain();
	end_of_test();
}
#endif /* CONFIG_RADIANT_SEARCH_MULTI_ADDR */

/* Does the armed window carry this device-number low byte in a filter? */
static bool window_has_lo(const struct fake_radio_arm *w, uint8_t lo)
{
	for (uint8_t i = 0u; i < w->n_filters; i++) {
		if (w->filters[i].addr[2] == lo) {
			return true;
		}
	}
	return false;
}

/*
 * A tracked slave notes its device in the seen cache on ITS channel's
 * frequency, not on whatever the sweep happens to be on. Setup: a keyless
 * channel on RF 71 acquires #D off the 57 sweep and tracks it on network 2's
 * unkeyed (public, 5B 25) address. A tracked frame arrives, so D is
 * noted - as heard on 71. A keyed wildcard slave on 57 then starts searching:
 * the cache must not steer it to a device heard on another frequency, so its
 * first window is the round-robin's next set, not D's set again.
 */
ZTEST(api, test_a_tracked_slaves_device_is_cached_on_its_own_frequency)
{
	const struct fake_radio_arm *w;
	uint8_t                      frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t                      len;
	uint16_t                     dev;
	uint8_t                      lo;
	radiant_time_t               t_acq;
	uint32_t                     n_before;

	api_long_match();

	/* A plain slave, not a background scan: a scan never leaves the search. */
	open_keyless_slave(CH, 2u, 71u, 0u);
	w = armed_search_window();
	air_device(w, 1u, 0x0500u, 0x0Bu, 1000u, &dev);
	t_acq = w->t_open + 1000u; /* the acquiring frame's own sync */
	lo = (uint8_t)(dev & 0xFFu);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "setup: the keyless slave did not acquire");

	/* The tracked channel hears network 2's own (unkeyed: public) address:
	 * queue a few of its device's frames on that address, one per period
	 * from the acquisition, and let the tracked slots run. */
	len = fake_radio_build_ant_frame(frame, dev, 0x0Bu, 5u, peer_payload);
	frame[0] = RADIANT_NET_ADDR_PUBLIC_0;
	frame[1] = RADIANT_NET_ADDR_PUBLIC_1;
	zassert_equal(6u, fake_radio_air_master(t_acq + PERIOD_US,
						PERIOD_US, 6u, frame, len));
	run_virtual_us(4u * PERIOD_US);
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));
	zassert_true(count_bcast_from(dev) >= 2u,
		     "setup: the tracked slave heard none of its own frames "
		     "(%u)", (unsigned int)count_bcast_from(dev));

	/* A keyed wildcard slave on 57 starts searching. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(1u,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(1u, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(1u, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(1u, (uint8_t)RF_INDEX));
	n_before = fake_radio_arm_count();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(1u));
	run_virtual_us(PERIOD_US);

	/* The first sweep window armed since channel 1 opened. */
	w = NULL;
	for (uint32_t i = n_before; i < fake_radio_arm_count(); i++) {
		const struct fake_radio_arm *a = fake_radio_arm(i);

		if (a != NULL && a->kind == FAKE_RADIO_ARM_RX &&
		    a->rc == RADIANT_RADIO_OK_RC && a->n_filters >= 2u) {
			w = a;
			break;
		}
	}
	zassert_not_null(w, "channel 1's sweep window was never armed");
	zassert_false(window_has_lo(w, lo),
		      "the cache steered a 57 searcher to #%u, a device last "
		      "heard on RF 71", (unsigned int)dev);

	(void)radiant_ant_channel_close(1u);
	fake_radio_advance(1000u);
	drain();
	end_of_test();
}

/*
 * A tracked channel owes its next window immediately, not one pump later -
 * the invariant a background scan lives or dies on. radiant_sched.c ends a
 * scan chunk at t_back(committed, lead), so if a tracked slave's next window
 * instead waits for api_pump_locked() on the event thread, the scan gets
 * armed with no end in the gap and the pump's later post preempts it. On the
 * bench this cost everything: 109 scan chunks armed unbounded vs 6 bounded,
 * frames_ok frozen at 15 for 14 s.
 *
 * This asserts the POST rather than discovery, because the mock's
 * synchronous completions make the gap unobservable otherwise (the sibling
 * discovery test passes with or without the fix) - on hardware arm_next()
 * runs inside the completion callback before the event thread is scheduled,
 * so pinning "the slot is refilled by the completion itself" is what
 * actually catches it.
 */
ZTEST(api, test_a_tracked_channel_reposts_its_next_window_without_a_pump)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev_a;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_lib_config_set((uint8_t)RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(CH));

	/* Acquire, so the channel is TRACKING and its slots are predicted. */
	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev_a);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "setup: the channel did not acquire");

	/* One pump for the FIRST tracked window, which legitimately comes
	 * from the pump since nothing has completed yet. The test is about
	 * its successor. */
	run_housekeeping();

	/* Run that window to completion and stop; drain() doesn't sleep, so
	 * anything pending now was put there by the completion itself. */
	{
		const struct fake_radio_arm *tw = last_arm_of(FAKE_RADIO_ARM_RX);

		zassert_not_null(tw, "no tracked window was armed after acquiring");
		zassert_false(tw->terminated,
			      "setup: the tracked window had already ended");
		fake_radio_advance_past_close(tw->t_close);
		drain();
	}

	zassert_true(radiant_sched_pending(CH),
		     "a tracked channel finished its window and left its slot "
		     "EMPTY, to be refilled by the next housekeeping pump. On "
		     "hardware the scheduler picks the next operation inside "
		     "that same completion, finds nothing committed, and arms "
		     "the background scan with no end - which the pump's later "
		     "post then preempts. That is how a paired sensor stops a "
		     "dongle discovering any others");

	end_of_test();
}

/* ---------------------------------------------------------------------------
 * A window that never armed
 * ---------------------------------------------------------------------------
 */

/* The setup every test below shares: a wildcard slave that finds one sensor and
 * settles into TRACKING. Written out once here rather than folded into
 * open_channel(), which configures a known device ID and never searches.
 * open_wildcard_slave_of_type() is the half before anything is aired. */
static void open_wildcard_slave_of_type(uint8_t type)
{
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_lib_config_set((uint8_t)RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH, type, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(CH));
}

static void open_and_acquire_slave_of_type(uint8_t type, uint16_t *out_dev)
{
	const struct fake_radio_arm *w;

	open_wildcard_slave_of_type(type);
	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, out_dev);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "setup: the channel did not acquire");
}

static void open_and_acquire_slave(uint16_t *out_dev)
{
	open_and_acquire_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
				       out_dev);
}

/*
 * The peer's frame for an ARBITRARY device number and control byte - the
 * acquired number is whatever the armed sweep set matched, so it cannot be the
 * file-scope DEVNUM that build_peer_frame() hardcodes. Hand-assembled for the
 * same reason as build_peer_frame(): running it through the encoder under test
 * would only assert the module agrees with itself.
 */
static uint8_t build_peer_frame_for(uint8_t *out, uint16_t devnum, uint8_t ctrl,
				    const uint8_t *payload8)
{
	out[0] = RADIANT_NET_ADDR_ANT_PLUS_0;
	out[1] = RADIANT_NET_ADDR_ANT_PLUS_1;
	out[2] = (uint8_t)(devnum & 0xFFu);
	out[3] = (uint8_t)(devnum >> 8);
	out[4] = 0x0Bu;              /* dev_type, as air_device() aired it */
	out[5] = 5u;                 /* trans_type, likewise */
	out[6] = ctrl;
	memcpy(&out[7], payload8, 8u);
	return AIR_LEN;
}

/* The acquired sensor transmitting in the middle of a window it is tracked in. */
static void air_tracked_frame(const struct fake_radio_arm *w, uint16_t number)
{
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len = fake_radio_build_ant_frame(frame, number, 0x0Bu, 5u,
						 peer_payload);

	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(w->t_open +
					   ((w->t_close - w->t_open) / 2u),
					   frame, len),
		      "could not put the tracked sensor on the air");
}

/*
 * The host's event filter (MESG_EVENT_FILTER_CONFIG) takes RX_FAIL off the
 * wire - bit 1, ANT Message Protocol and Usage Rev 5.1 9.5.2.28 - but the
 * dongle's own loss accounting runs at post time and must still see every
 * miss: "unexplained loss must be 0" is an A/B gate that reads it.
 *
 * A tracked master that has gone quiet, six periods (fewer than the eight that
 * drop a channel to search): the first three with RX_FAIL filtered, the last
 * three with the filter cleared as the control.
 */
ZTEST(api, test_a_filtered_rx_fail_never_reaches_the_host_but_is_still_counted)
{
	uint16_t dev;
	uint32_t missed_before;
	uint32_t missed_filtered;
	uint32_t filtered_before;

	api_long_match();

	open_and_acquire_slave(&dev);

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_event_filtering_set(0x0002u));
	missed_before = radiant_api_stats_get()->slots_missed;
	filtered_before = radiant_event_stats_get()->filtered;
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;

	run_virtual_us(3u * PERIOD_US);

	missed_filtered = radiant_api_stats_get()->slots_missed - missed_before;
	zassert_true(missed_filtered >= 2u,
		     "setup: the silent master produced %u misses",
		     (unsigned int)missed_filtered);
	zassert_equal(0u, count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL),
		      "the host received RX_FAIL with it filtered");
	zassert_true(radiant_event_stats_get()->filtered - filtered_before >=
			     missed_filtered,
		     "the misses were counted by the loss accounting (%u) but "
		     "the event layer never saw (and filtered) as many RX_FAILs "
		     "(%u)", (unsigned int)missed_filtered,
		     (unsigned int)(radiant_event_stats_get()->filtered -
				    filtered_before));
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "setup: the channel dropped to search");

	/* Control: the same silence with no filter does reach the host. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_event_filtering_set(0u));
	run_virtual_us(2u * PERIOD_US);
	zassert_true(count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL) >= 1u,
		     "control: with no filter the host got no RX_FAIL either, so "
		     "the zero above proves nothing");

	end_of_test();
}

/*
 * advanced_options_3 claims only what is implemented: advanced burst and event
 * filtering. Search sharing, selective data update and encrypted channel only
 * stored configuration (or, for encryption, describe a mode that is refused),
 * so they read 0 - 0x05, not the 0xD5 this byte used to carry - while the
 * commands behind them are still accepted: a host with no recovery path for an
 * error is worse off than one whose setting quietly does nothing.
 */
ZTEST(api, test_capabilities_claim_only_what_is_implemented)
{
	uint8_t caps[RADIANT_WIRE_MESG_CAPABILITIES_SIZE];
	uint8_t adv3;
	uint8_t mask[RADIANT_WIRE_ANT_MAX_PAYLOAD_SIZE] = { 0u };

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_capabilities_get(caps));
	adv3 = caps[RADIANT_WIRE_CAPABILITIES_OFFSET_ADVANCED_OPTIONS_3];

	zassert_equal(0x05u, adv3, "advanced_options_3 is 0x%02x", adv3);
	/* Max networks: eight, as libant and the Garmin USB-m report. */
	zassert_equal(8u, caps[RADIANT_WIRE_CAPABILITIES_OFFSET_MAX_NETWORKS]);
	zassert_equal((uint8_t)RADIANT_CHANNEL_NETWORK_COUNT,
		      caps[RADIANT_WIRE_CAPABILITIES_OFFSET_MAX_NETWORKS]);
	zassert_true((adv3 & RADIANT_WIRE_CAPABILITIES_EVENT_FILTERING_ENABLED) != 0u);
	zassert_true((adv3 & RADIANT_WIRE_CAPABILITIES_ADVANCED_BURST_ENABLED) != 0u);
	zassert_equal(0u, adv3 & RADIANT_WIRE_CAPABILITIES_SEARCH_SHARING_ENABLED);
	zassert_equal(0u, adv3 & RADIANT_WIRE_CAPABILITIES_SELECTIVE_DATA_UPDATE_ENABLED);
	zassert_equal(0u, adv3 & RADIANT_WIRE_CAPABILITIES_ENCRYPTED_CHANNEL_ENABLED);

	/* Not advertised is not refused: the host's setup sequence still works. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_sdu_mask_set(0u, mask));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_event_filtering_set(0x0006u));

	api_assert_no_viol();
}

/*
 * The serial-number bit and the request it advertises can never disagree.
 * Advertising a capability whose request answers INVALID_MESSAGE is the trap
 * docs/gotchas.md names, and Zwift does ask for 0x61. This image's hwinfo may
 * or may not provide a device ID, so the assertion is the agreement itself
 * plus, when there is a serial, that it is stable across calls.
 */
ZTEST(api, test_serial_number_bit_matches_the_request)
{
	uint8_t caps[RADIANT_WIRE_MESG_CAPABILITIES_SIZE];
	uint32_t first = 0u;
	uint32_t again = 0u;
	radiant_ant_err_t err = radiant_ant_serial_number_get(&first);
	bool advertised;

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_capabilities_get(caps));
	advertised = (caps[RADIANT_WIRE_CAPABILITIES_OFFSET_ADVANCED_OPTIONS] &
		      RADIANT_WIRE_CAPABILITIES_SERIAL_NUMBER_ENABLED) != 0u;

	if (err == (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR) {
		zassert_true(advertised, "serial answers but the bit is clear");
		zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
			      radiant_ant_serial_number_get(&again));
		zassert_equal(first, again, "serial changed: 0x%08x -> 0x%08x",
			      first, again);
	} else {
		zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE, err,
			      "a refusal must be INVALID_MESSAGE, got %d", err);
		zassert_false(advertised, "bit set but the serial is refused");
	}

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED,
		      radiant_ant_serial_number_get(NULL));

	api_assert_no_viol();
}

/*
 * ONE SENSOR GOING AWAY MUST NOT COST THE OTHER ITS SLOTS.
 *
 * The sibling test above guards the SWEEP against starvation. Its only
 * assertion about the tracked channel is `count_bcast_on(1u) > 0u`, which is
 * there to prove the test is measuring what it claims - it cannot detect a
 * tracked channel losing half its packets, and on real hardware that is
 * exactly what happened.
 *
 * captures/zwift-20260818-160751.pcap, a Zwift session on the fixed firmware.
 * A power meter on channel 1 and a heart-rate strap on channel 2, both
 * tracking. The strap was switched off at t=157.289. Channel 1 carried on
 * perfectly for another eight slots. Then channel 2 exhausted its eight misses
 * and went to search (EVENT_RX_FAIL_GO_TO_SEARCH, t=159.259), and from
 * t=159.796 channel 1 - still at full signal, still on the air - returned
 * OK FAIL OK FAIL OK FAIL for the rest of the session:
 *
 *     loss on channel 1 before channel 2 searched:  10.6%  (452 slots)
 *     loss on channel 1 after:                      44.4%  ( 18 slots)
 *
 * The step tracks channel 2's change of STATE, not its going off the air 2.3 s
 * earlier, so it is not an RF effect. A background scan does NOT do this
 * (channel 2 measured 8.3% loss while a scan ran against 8.0% while none did),
 * which is what makes this a separate test rather than a tightening of that
 * one: the two search modes reach the scheduler by different paths.
 *
 * The loss floor in the room that day was 8-12%, so this asserts a bound well
 * clear of it rather than perfection - a scheduler that yields correctly loses
 * nothing here, since the mock drops no frames at all.
 */
ZTEST(api, test_a_channel_that_drops_to_search_does_not_starve_one_still_tracking)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev_a;
	uint16_t                     dev_b;
	radiant_time_t               t_acq;
	uint32_t                     served;
	uint32_t                     rx_fail;

	api_long_match();
	/* 5 s at the ANT+ period. Kept short so the counts below stay inside
	 * MSGLOG_MAX after the log is reset. */
	const uint32_t               slots = 20u;

	/* Channel 0 acquires device A. */
	open_and_acquire_slave(&dev_a);
	t_acq = radiant_radio_now();

	/* Channel 1, an ordinary wildcard slave, acquires device B. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(1u,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(1u, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(1u, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(1u, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(1u));

	w = armed_search_window();
	air_device(w, 1u, 0x0600u, 0x0Bu, 1000u, &dev_b);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u),
		      "setup: channel 1 did not acquire the second device");

	/*
	 * Device A transmits for the whole test. Device B never transmits
	 * again - it has been switched off, exactly as the strap was - so
	 * channel 1 runs out its eight misses and falls back to search.
	 */
	air_repeating(dev_a, 0x0Bu, t_acq + PERIOD_US, 40u + slots);

	run_virtual_us(4000000u);
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(1u),
		      "setup: channel 1 never fell back to search, so this test "
		      "is not measuring what it claims to measure");

	/* Measure only from here: the misses that put channel 1 into search
	 * are not what is under test. */
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;

	run_virtual_us((uint64_t)slots * PERIOD_US);

	served = count_bcast_on(CH);
	rx_fail = count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL);

	zassert_true(n_msg <= MSGLOG_MAX,
		     "the message log overflowed, so the counts below are not "
		     "trustworthy (%u messages)", n_msg);
	zassert_true(served * 4u >= slots * 3u,
		     "channel 1 dropped to search and channel 0 lost its slots: "
		     "%u of %u served, %u RX_FAIL. A searching channel must "
		     "yield the radio to a tracking one every period, not every "
		     "other one",
		     served, slots, rx_fail);

	(void)radiant_ant_channel_close(1u);
	(void)radiant_ant_channel_close(CH);
	fake_radio_advance(1000u);
	drain();

	/* end_of_test()'s ending, minus the one violation a run this long
	 * always provokes - see the same exception in
	 * test_the_scan_keeps_finding_devices_while_another_channel_tracks:
	 * seconds of tracked channel plus a sweep is hundreds of arm calls
	 * against a 64-entry mock log, so FAKE_RADIO_VIOL_LOG_FULL here is the
	 * harness running out of room, not a firmware contract violation. */
	zassert_true(fake_radio_is_idle(), "radio not idle: %s",
		     fake_radio_busy_reason());
	for (uint32_t i = 0u; i < fake_radio_viol_count() &&
			      i < (uint32_t)FAKE_RADIO_VIOL_MAX; i++) {
		enum fake_radio_viol code = fake_radio_viol(i)->code;

		zassert_true(code == FAKE_RADIO_VIOL_LOG_FULL ||
				     code == FAKE_RADIO_VIOL_NONE,
			     "contract violation: %s",
			     fake_radio_viol_name(code));
	}
}

/*
 * THE RECEIVE SIDE, WHICH NOTHING COVERED: a tracking SLAVE handed one
 * acknowledged packet must tell its host about it exactly once.
 *
 * Everything above tests the MASTER as the acknowledger, because a tracking
 * slave needs a peer to acquire from first and that setup did not exist here
 * until open_and_acquire_slave_of_type(). The gap mattered: measured on
 * hardware 2026-08-17, a dongle RECEIVING acknowledged data posted it to the
 * host ~600 times a second - 21,234 messages for 16 exchanges - while its
 * broadcast delivery collapsed from ~150 to 4. The originator's own log
 * accounts for only 169 transmits in 34 s, so the amplification is in software
 * on this path, not on the air.
 *
 * One packet and a whole further period, rather than a long run: anything that
 * repeats per slot has room to repeat here, and a single exchange keeps the
 * expected count at exactly 1 with no arithmetic to get wrong.
 */
ZTEST(api, test_a_tracking_slave_reports_one_message_per_acknowledged_packet)
{
	uint16_t                     dev;
	const struct fake_radio_arm *w;
	uint8_t                      frame[AIR_LEN];
	radiant_time_t               t_data;

	api_long_match();

	open_and_acquire_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE, &dev);

	/* The first tracked window legitimately comes from the pump - nothing
	 * has completed yet. */
	run_housekeeping();
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(w, "setup: no tracked window was armed after acquiring");
	zassert_false(w->terminated,
		      "setup: the tracked window had already ended");

	t_data = w->t_open + ((w->t_close - w->t_open) / 2u);
	(void)build_peer_frame_for(frame, dev, RADIANT_CTRL_BURST_LAST_SEQ0,
				   peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(t_data, frame, AIR_LEN),
		      "could not put the acknowledged packet on the air");

	fake_radio_advance_to(t_data + RADIANT_TRANSFER_REPLY_US + PERIOD_US);
	drain();

	/*
	 * Asserted on the uncapped total FIRST, because count_msgs() only scans
	 * the first MSGLOG_MAX records - under the flood it would report 64 and
	 * hide the size of what it found. n_msg counts every attempt.
	 */
	zassert_true(n_msg < 16u,
		     "one acknowledged packet produced %u host messages in a "
		     "single period; the receive path is amplifying",
		     (unsigned)n_msg);
	zassert_equal(1u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "one acknowledged packet became %u acknowledged-data "
		      "messages",
		      (unsigned)count_msgs(
			      (uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID));

	end_of_test();
}

/*
 * An inbound burst is numbered for the host 0,1,2,3,1,2,3,... - 0 marks only
 * the first packet (review 2026-10-31, A5-1 / O1 SF-8). The bridge's own TX
 * side decodes seq 0 as "start of a transfer", and the code used to send the
 * packet COUNT masked to two bits, so packet 5 read 0 again.
 *
 * One packet per tracked window: the host-facing sequence depends only on
 * the order of rx_data() calls, not on the burst's on-air spacing. On a
 * SLAVE_RX_ONLY channel, which acknowledges nothing and so never follows a
 * burst: an acknowledging channel now follows it and, given one packet per
 * period, ends it as abandoned after its repeated acknowledgements run out
 * (test_a_burst_the_peer_abandons_raises_rx_failed_once). Air spacing is
 * test_an_inbound_burst_at_air_spacing_is_delivered_whole.
 */
ZTEST(api, test_an_inbound_burst_numbers_packets_0_1_2_3_1_2_3)
{
	static const uint8_t want_seq[9] = { 0u, 1u, 2u, 3u, 1u, 2u, 3u, 1u, 2u };
	uint16_t                     dev;
	const struct fake_radio_arm *w;
	uint8_t                      frame[AIR_LEN];
	radiant_time_t               t_data;
	uint32_t                     i;
	uint32_t                     k = 0u;

	api_long_match();

	open_and_acquire_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
				       &dev);
	run_housekeeping();

	for (i = 0u; i < 9u; i++) {
		uint8_t ctrl;

		if (i == 8u) {
			ctrl = RADIANT_CTRL_BURST_LAST_SEQ0;
		} else {
			ctrl = ((i & 1u) == 0u) ? RADIANT_CTRL_BURST_SEQ0
						: RADIANT_CTRL_BURST_SEQ1;
		}
		if (fake_radio_is_idle()) {
			run_housekeeping();
		}
		w = last_arm_of(FAKE_RADIO_ARM_RX);
		zassert_not_null(w, "packet %u: no tracked window armed", i);
		zassert_false(w->terminated,
			      "packet %u: the tracked window had already ended", i);

		t_data = w->t_open + ((w->t_close - w->t_open) / 2u);
		(void)build_peer_frame_for(frame, dev, ctrl, peer_payload);
		zassert_equal(RADIANT_RADIO_OK_RC,
			      fake_radio_air_frame(t_data, frame, AIR_LEN));
		fake_radio_advance_to(t_data + RADIANT_TRANSFER_REPLY_US + 1000u);
		drain();
	}

	zassert_equal(9u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID),
		      "expected nine burst-data messages, got %u",
		      (unsigned)count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID));
	for (i = 0u; i < n_msg && i < MSGLOG_MAX; i++) {
		uint8_t b0;

		if (msglog[i].id != (uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID) {
			continue;
		}
		b0 = msglog[i].data[0];
		zassert_equal(want_seq[k],
			      (uint8_t)((b0 >> RADIANT_WIRE_BURST_HEADER_SEQ_SHIFT) &
					RADIANT_WIRE_BURST_HEADER_SEQ_MASK),
			      "packet %u carried seq %u, want %u", k,
			      (unsigned)((b0 >> RADIANT_WIRE_BURST_HEADER_SEQ_SHIFT) &
					 RADIANT_WIRE_BURST_HEADER_SEQ_MASK),
			      (unsigned)want_seq[k]);
		zassert_equal(k == 8u, (b0 & RADIANT_WIRE_BURST_HEADER_LAST) != 0u,
			      "packet %u: LAST flag wrong", k);
		/* Rev 5.1 section 7.1.1: only the first message of a
		 * received burst carries extended data (lib config is 0xE0
		 * here). Channel byte + 8 is 9; packet 0 has the tail. */
		if (k == 0u) {
			zassert_true(msglog[i].len > 9u,
				     "burst packet 0 lost its extended data");
		} else {
			zassert_equal(9u, msglog[i].len,
				      "burst packet %u carries %u bytes; only "
				      "packet 0 may carry extended data", k,
				      (unsigned)msglog[i].len);
		}
		zassert_equal(CH, b0 & RADIANT_WIRE_BURST_HEADER_CHANNEL_MASK);
		k++;
	}
	zassert_equal(9u, k);

	end_of_test();
}

/* ---------------------------------------------------------------------------
 * Inbound bursts at real air spacing (TODO items 1-3)
 *
 * The test above airs one packet per tracked slot, which no originator does:
 * a real one sends each packet 1550 us after the acknowledgement of the one
 * before, inside one period. Until 2026-11-12 RadiANT acknowledged packet 0
 * and stopped listening, so a burst sent to it never got past packet 0.
 * ---------------------------------------------------------------------------
 */

/* Index of the first channel event `code` on `ch` in the log, or -1. */
static int index_of_channel_event(uint8_t ch, uint8_t code)
{
	uint32_t i;

	for (i = 0u; i < n_msg && i < MSGLOG_MAX; i++) {
		if (msglog[i].id == (uint8_t)RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
		    msglog[i].len >= 3u && msglog[i].data[0] == ch &&
		    msglog[i].data[1] == (uint8_t)RADIANT_WIRE_MESG_EVENT_ID &&
		    msglog[i].data[2] == code) {
			return (int)i;
		}
	}
	return -1;
}

/* The armed, not yet run, receive window filtering on `dev`. */
static const struct fake_radio_arm *armed_rx_for(uint16_t dev)
{
	uint32_t n = fake_radio_arm_count();

	while (n > 0u) {
		const struct fake_radio_arm *a = fake_radio_arm(--n);

		if (a == NULL || a->kind != FAKE_RADIO_ARM_RX ||
		    a->rc != RADIANT_RADIO_OK_RC || a->n_filters != 1u) {
			continue;
		}
		if (a->filters[0].addr[2] == (uint8_t)(dev & 0xFFu) &&
		    a->filters[0].addr[3] == (uint8_t)(dev >> 8)) {
			return a;
		}
	}
	return NULL;
}

/* Step the mock until a receive window for `dev` is armed and has not opened
 * yet, so a frame can be put at its centre. With two channels the scheduler
 * arms whichever is due first, so "the last RX" is not enough. */
static const struct fake_radio_arm *await_tracked_window(uint16_t dev)
{
	uint32_t guard;

	for (guard = 0u; guard < 64u; guard++) {
		const struct fake_radio_arm *w = armed_rx_for(dev);

		if (w != NULL && !w->terminated && w->t_open > radiant_radio_now()) {
			return w;
		}
		if (!fake_radio_step()) {
			break;
		}
		drain();
	}
	zassert_unreachable("no tracked window for device %u was armed",
			    (unsigned)dev);
	return NULL;
}

/*
 * A burst of `n` packets from the tracked master `dev`, aired the way a real
 * originator spaces it: packet 0 at the centre of the tracked window armed
 * now, every later packet RADIANT_TRANSFER_NEXT_PACKET_US after RadiANT's
 * acknowledgement of the one before. Only the first `send` go on the air, so
 * send < n is a peer that stops mid-burst. Each acknowledgement is checked at
 * +1560 (+2190 for packet 0, which opens the slot) with the right control
 * byte. Returns packet 0's t_sync.
 */
static radiant_time_t air_inbound_burst(uint16_t dev, uint32_t n, uint32_t send)
{
	const struct fake_radio_arm *w = await_tracked_window(dev);
	uint8_t                      frame[AIR_LEN];
	uint8_t                      pay[8];
	radiant_time_t               t;
	radiant_time_t               t0;
	uint32_t                     i;

	t0 = w->t_open + ((w->t_close - w->t_open) / 2u);
	t = t0;

	for (i = 0u; i < send; i++) {
		const struct fake_radio_arm *tx;
		uint8_t                      ctrl = 0u;

		zassert_equal(RADIANT_TRANSFER_OK,
			      radiant_transfer_ctrl(i, i + 1u == n, true, &ctrl));
		memset(pay, 0, sizeof(pay));
		pay[0] = (uint8_t)i;
		pay[7] = 0xA5u;
		(void)build_peer_frame_for(frame, dev, ctrl, pay);
		zassert_equal(RADIANT_RADIO_OK_RC,
			      fake_radio_air_frame(t, frame, AIR_LEN));
		fake_radio_advance_past_frame(t);

		tx = last_arm_of(FAKE_RADIO_ARM_TX);
		zassert_not_null(tx, "packet %u was not acknowledged", i);
		/* 0x8A opens the master's slot: answered on the slot-reply
		 * turnaround, as a Garmin slave answers it. */
		zassert_equal(t + (i == 0u ? RADIANT_TRANSFER_OPENER_REPLY_US
					   : RADIANT_TRANSFER_REPLY_US),
			      tx->t_sync_at,
			      "packet %u: acknowledgement misplaced", i);
		zassert_equal(radiant_ctrl_reply_for(ctrl), tx->body[BODY_CTRL],
			      "packet %u (0x%02X) acknowledged with 0x%02X", i,
			      ctrl, tx->body[BODY_CTRL]);
		fake_radio_advance_past_tx(tx->t_sync_at);
		t = tx->t_sync_at + RADIANT_TRANSFER_NEXT_PACKET_US;
	}
	return t0;
}

ZTEST(api, test_an_inbound_burst_at_air_spacing_is_delivered_whole)
{
	static const uint8_t want_seq[9] = { 0u, 1u, 2u, 3u, 1u, 2u, 3u, 1u, 2u };
	const struct fake_radio_arm *w;
	uint16_t                     dev;
	radiant_time_t               t0;
	uint32_t                     acks0;
	uint32_t                     acks = 0u;
	uint32_t                     i;
	uint32_t                     k = 0u;

	api_long_match();

	open_and_acquire_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE, &dev);
	run_housekeeping();
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;
	acks0 = fake_radio_stats()->arms_tx;

	t0 = air_inbound_burst(dev, 9u, 9u);
	acks = fake_radio_stats()->arms_tx - acks0;
	/* The window after LAST closes empty: the burst is complete. */
	fake_radio_advance(3000u);
	drain();

	zassert_equal(9u, acks, "%u acknowledgements for nine packets", acks);
	zassert_equal(9u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID),
		      "%u of nine burst packets reached the host",
		      (unsigned)count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID));
	for (i = 0u; i < n_msg && i < MSGLOG_MAX; i++) {
		uint8_t b0;

		if (msglog[i].id != (uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID) {
			continue;
		}
		b0 = msglog[i].data[0];
		zassert_equal(want_seq[k],
			      (uint8_t)((b0 >> RADIANT_WIRE_BURST_HEADER_SEQ_SHIFT) &
					RADIANT_WIRE_BURST_HEADER_SEQ_MASK),
			      "packet %u carried the wrong host sequence", k);
		zassert_equal(k == 8u, (b0 & RADIANT_WIRE_BURST_HEADER_LAST) != 0u,
			      "packet %u: LAST flag wrong", k);
		zassert_equal((uint8_t)k, msglog[i].data[1],
			      "packet %u delivered out of order", k);
		if (k == 0u) {
			zassert_true(msglog[i].len > 9u,
				     "burst packet 0 lost its extended data");
		} else {
			zassert_equal(9u, msglog[i].len,
				      "only packet 0 may carry extended data");
		}
		k++;
	}
	zassert_equal(-1, index_of_channel_event(CH, RADIANT_WIRE_EVENT_TRANSFER_RX_FAILED),
		      "a complete burst was reported failed");

	/* The slot clock stays anchored on packet 0, the one frame that was
	 * in the master's slot. Re-anchoring on each continuation packet
	 * walked it by 3.11 ms a packet. */
	zassert_equal(t0 + PERIOD_US, radiant_channel_next_slot(CH),
		      "the continuation packets moved the slot clock by %d us",
		      (int)(radiant_channel_next_slot(CH) - (t0 + PERIOD_US)));

	/* And the next tracked window is armed already, from the burst's own
	 * terminal - not left for the 50 ms pump. No run_housekeeping() here. */
	zassert_true(radiant_sched_pending(CH),
		     "the burst ended and left the channel with nothing posted");
	w = armed_rx_for(dev);
	zassert_not_null(w);
	zassert_false(w->terminated);
	zassert_true(w->t_open < t0 + PERIOD_US && w->t_close > t0 + PERIOD_US,
		     "the window after the burst is not on the slot");

	end_of_test();
}

/* A slave acquired on a channel period of `period` counts. */
static void open_and_acquire_slave_with_period(uint16_t period, uint16_t *out_dev)
{
	const struct fake_radio_arm *w;

	zassert_ok(radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_ok(radiant_ant_lib_config_set((uint8_t)RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS));
	zassert_ok(radiant_ant_channel_assign(CH, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 0u, 0u));
	zassert_ok(radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_ok(radiant_ant_channel_period_set(CH, period));
	zassert_ok(radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_ok(radiant_ant_channel_open(CH));

	/* Heard near the END of the search window: the first predicted slot
	 * is one period after this frame, and at the shortest period it would
	 * otherwise already be behind the window's close. */
	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu,
		   (uint32_t)(w->t_close - w->t_open) - 1000u, out_dev);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "setup: the channel did not acquire");
}

/*
 * A burst longer than eight periods. Nothing is posted for the channel while
 * the engine follows it, so the slot clock is many periods stale when it ends;
 * posting those instants would count a miss for each and send the channel to
 * search with its master transmitting the whole time. The shortest legal
 * period keeps the burst short enough for the mock's logs.
 */
ZTEST(api, test_a_burst_longer_than_eight_periods_does_not_drop_to_search)
{
	const uint16_t               period = (uint16_t)RADIANT_CHANNEL_PERIOD_MIN_COUNTS;
	const uint32_t               period_us = radiant_channel_counts_to_us(period);
	const uint32_t               n = 30u;
	uint16_t                     dev;
	uint32_t                     k;
	uint32_t                     narrow;

	api_long_match();

	open_and_acquire_slave_with_period(period, &dev);
	/* The pump, without run_housekeeping()'s idle assertion: at this
	 * period the first tracked window may already be armed. */
	api_housekeep_passes();
	/* Lock the guard estimator on a clean master first, so the window
	 * after the burst is the narrow one unless the burst widened it. */
	for (k = 0u; k < 2u * RADIANT_CHANNEL_GUARD_LOCK_SLOTS; k++) {
		const struct fake_radio_arm *w = await_tracked_window(dev);

		air_tracked_frame(w, dev);
		fake_radio_advance_past_close(w->t_close);
		drain();
	}
	narrow = radiant_channel_guard_us(CH);
	zassert_true(narrow < 150u,
		     "setup: the guard did not narrow below 150 us (%u)", narrow);
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;

	zassert_true((uint64_t)n * RADIANT_TRANSFER_PACKET_US > 8u * (uint64_t)period_us,
		     "setup: the burst is not longer than eight periods");
	(void)air_inbound_burst(dev, n, n);
	fake_radio_advance(3000u);
	drain();

	/* Every packet reaches the host when the queue's data slots hold the
	 * whole burst. A sized-down stack (radiant.api.ch4) has a 32-slot queue
	 * with 16 for data, and this mock delivers the burst with no drain
	 * between packets, which a real drain (woken per packet) never allows;
	 * there the claim under test is the channel-state one below. */
	if (n <= RADIANT_EVENT_QUEUE_DEPTH - RADIANT_EVENT_TERMINAL_RESERVE) {
		zassert_equal(n, count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID));
	}
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "a long burst sent the channel back to search");
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH));
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_RX_FAIL),
		      "periods spent in a burst were counted as missed slots");
	zassert_true(radiant_channel_next_slot(CH) > radiant_radio_now(),
		     "the slot clock was left in the past");

	/* The periods the burst stepped over went unmeasured, so the first
	 * window after it is wide: a master 150 us off the extrapolated grid
	 * (outside the narrow guard) is still heard. */
	{
		const struct fake_radio_arm *w = await_tracked_window(dev);
		radiant_time_t slot = w->t_open + ((w->t_close - w->t_open) / 2u);
		uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
		uint8_t len = fake_radio_build_ant_frame(frame, dev, 0x0Bu, 5u,
							 peer_payload);

		zassert_true(w->t_close > slot + 150u,
			     "the window after a long burst is still narrow "
			     "(+/-%u us)", (unsigned)(w->t_close - slot));
		zassert_equal(RADIANT_RADIO_OK_RC,
			      fake_radio_air_frame(slot + 150u, frame, len));
		fake_radio_advance_past_close(w->t_close);
		drain();
	}
	zassert_equal(1u, count_bcast_on(CH),
		      "a master 150 us off-grid after the burst was not heard");
	zassert_equal(narrow, radiant_channel_guard_us(CH),
		      "the guard did not come back after a heard slot");

	/* And the master is heard again on its own grid. */
	for (k = 0u; k < 2u; k++) {
		const struct fake_radio_arm *w = await_tracked_window(dev);

		air_tracked_frame(w, dev);
		fake_radio_advance_past_close(w->t_close);
		drain();
	}
	zassert_equal(3u, count_bcast_on(CH),
		      "the master's broadcasts after the burst were not heard");
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));

	end_of_test();
}

/*
 * A second, broadcast-only channel whose slot falls INSIDE the first channel's
 * burst, by construction: channel 1 is acquired on a phase that puts its slot
 * BURST_OVERLAP_US after channel 0's, and the burst opens on channel 0's slot.
 * Contention is then certain, not a matter of where two acquisitions happened
 * to land (the test this replaced never checked that they overlapped at all).
 *
 * The rule pinned: the burst's acknowledgements win. air_inbound_burst()
 * asserts every ACK at its instant, so a tracked window that displaced one
 * fails the test there. Channel 1 may lose the one overlapped slot, no more:
 * it stays TRACKING and hears the two slots after it.
 */
#define BURST_OVERLAP_US \
	(RADIANT_TRANSFER_OPENER_REPLY_US + 2u * RADIANT_TRANSFER_PACKET_US)

static void test_a_second_channel_keeps_tracking_across_a_burst_run(void)
{
	const struct fake_radio_arm *w = NULL;
	const uint32_t               n = 9u;
	uint16_t                     dev_a;
	uint16_t                     dev_b;
	radiant_time_t               g0;
	radiant_time_t               t_b = 0u;
	radiant_time_t               t0;
	radiant_time_t               slot_b;
	uint32_t                     tries;

	zassert_true(BURST_OVERLAP_US + 1000u <
			     RADIANT_TRANSFER_OPENER_REPLY_US +
				     (n - 1u) * RADIANT_TRANSFER_PACKET_US,
		     "setup: the overlap is not inside the burst");

	open_and_acquire_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE, &dev_a);
	g0 = radiant_channel_next_slot(CH);

	zassert_ok(radiant_ant_channel_assign(1u, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
				       0u, 0u));
	zassert_ok(radiant_ant_channel_id_set(1u, 0u, 0u, 0u));
	zassert_ok(radiant_ant_channel_period_set(1u, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_ok(radiant_ant_channel_radio_freq_set(1u, RF_INDEX));
	zassert_ok(radiant_ant_channel_open(1u));

	/* Find a search window holding an instant on channel 0's grid plus
	 * the overlap; a channel acquired there has its slots on that phase. */
	for (tries = 0u; tries < 256u; tries++) {
		const struct fake_radio_arm *c = last_arm_of(FAKE_RADIO_ARM_RX);

		if (c != NULL && !c->terminated &&
		    (c->n_filters >= 2u || c->filters[0].wild_last) &&
		    c->t_open > radiant_radio_now()) {
			radiant_time_t lo = c->t_open + 1000u;
			radiant_time_t hi = c->t_close - 1000u;
			radiant_time_t base = g0 + BURST_OVERLAP_US;

			if (base < lo) {
				base += ((lo - base + PERIOD_US - 1u) / PERIOD_US) *
					PERIOD_US;
			} else {
				base -= ((base - lo) / PERIOD_US) * PERIOD_US;
			}
			if (hi > lo && base <= hi) {
				w = c;
				t_b = base;
				break;
			}
		}
		if (!fake_radio_step()) {
			break;
		}
		drain();
	}
	zassert_not_null(w, "setup: no search window reaches the chosen phase");
	air_device(w, 1u, 0x0600u, 0x0Bu, (uint32_t)(t_b - w->t_open), &dev_b);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u),
		      "setup: channel 1 did not acquire");
	air_repeating(dev_b, 0x0Bu, t_b + PERIOD_US, 16u);

	/* Start counting at channel 0's slot, so channel 1's slot a period
	 * before the overlap is not in the count. */
	(void)await_tracked_window(dev_a);
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;
	t0 = air_inbound_burst(dev_a, n, n);
	fake_radio_advance(3000u);
	drain();

	/* The overlap really happened: channel 1's slot is inside the burst. */
	slot_b = t0 + BURST_OVERLAP_US;
	zassert_equal(0u, (uint32_t)((slot_b - t_b) % PERIOD_US),
		      "setup: channel 1's slot is not at the chosen phase");
	zassert_equal(n, count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID),
		      "the burst lost packets to the second channel");
	zassert_equal(-1, index_of_channel_event(CH, RADIANT_WIRE_EVENT_TRANSFER_RX_FAILED));

	/* Through the overlapped slot and the two after it. */
	run_virtual_us((uint64_t)(slot_b + 2u * PERIOD_US + 5000u -
				  radiant_radio_now()));
	zassert_true(count_bcast_on(1u) >= 2u,
		     "channel 1 heard %u of its three slots from the overlap on",
		     count_bcast_on(1u));
	zassert_true(count_channel_events(1u, RADIANT_WIRE_EVENT_RX_FAIL) <= 1u,
		     "channel 1 lost %u slots to one burst",
		     count_channel_events(1u, RADIANT_WIRE_EVENT_RX_FAIL));
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u));

	(void)radiant_ant_channel_close(1u);
	end_of_test();
}

ZTEST(api, test_a_second_channel_keeps_tracking_across_a_burst)
{
	api_long_match();
	test_a_second_channel_keeps_tracking_across_a_burst_run();
}

/* The shipping short match (ADR 0022): the same scenario through one
 * wild_last search window (backend drift item 7 review). */
ZTEST(api, test_a_second_channel_keeps_tracking_across_a_burst_short_match)
{
	zassert_true(radiant_radio_caps_get()->filter_wildcard_dev);
	test_a_second_channel_keeps_tracking_across_a_burst_run();
}

/* The peer stops mid-burst: exactly one EVENT_TRANSFER_RX_FAILED, and the
 * next acknowledged message is labelled as one, not as burst packet 4. */
ZTEST(api, test_a_burst_the_peer_abandons_raises_rx_failed_once)
{
	const struct fake_radio_arm *w;
	uint8_t                      frame[AIR_LEN];
	radiant_time_t               t;
	uint16_t                     dev;

	api_long_match();

	open_and_acquire_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE, &dev);
	run_housekeeping();
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;

	(void)air_inbound_burst(dev, 9u, 3u);
	/* Twenty repeated acknowledgements, ~66 ms, then the burst is over. */
	fake_radio_advance(100000u);
	drain();

	zassert_equal(3u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID));
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_RX_FAILED),
		      "an abandoned burst must raise RX_FAILED exactly once");
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));

	w = await_tracked_window(dev);
	t = w->t_open + ((w->t_close - w->t_open) / 2u);
	(void)build_peer_frame_for(frame, dev, RADIANT_CTRL_BURST_LAST_SEQ0,
				   peer_payload);
	zassert_ok(fake_radio_air_frame(t, frame, AIR_LEN));
	fake_radio_advance_to(t + RADIANT_TRANSFER_REPLY_US + 1000u);
	drain();
	zassert_equal(1u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "the next acknowledged message was labelled burst data");
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_RX_FAILED));

	end_of_test();
}

/* Closing mid-burst: RX_FAILED, then CHANNEL_CLOSED, once each. */
ZTEST(api, test_closing_mid_burst_reports_rx_failed_before_channel_closed)
{
	uint16_t dev;
	int      i_failed;
	int      i_closed;

	api_long_match();

	open_and_acquire_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE, &dev);
	run_housekeeping();
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;

	(void)air_inbound_burst(dev, 9u, 2u);
	zassert_ok(radiant_ant_channel_close(CH));
	fake_radio_advance(1000u);
	drain();

	i_failed = index_of_channel_event(CH, RADIANT_WIRE_EVENT_TRANSFER_RX_FAILED);
	i_closed = index_of_channel_event(CH, RADIANT_WIRE_EVENT_CHANNEL_CLOSED);
	zassert_true(i_failed >= 0, "closing mid-burst raised no RX_FAILED");
	zassert_true(i_closed >= 0, "the close never completed");
	zassert_true(i_failed < i_closed,
		     "RX_FAILED came after CHANNEL_CLOSED (%d, %d)", i_failed,
		     i_closed);
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_RX_FAILED));
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_CHANNEL_CLOSED));

	end_of_test();
}

/* A slave's burst into our master's turnaround window: followed to the end,
 * and the master's grid is untouched by it. */
ZTEST(api, test_a_master_follows_a_slave_originated_burst)
{
	uint8_t                      frame[AIR_LEN];
	uint8_t                      pay[8] = { 0u };
	radiant_time_t               t_tx;
	radiant_time_t               t;
	uint32_t                     missed0;
	uint32_t                     i;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	(void)run_one_quiet_period();
	host_writes_broadcast();
	t_tx = run_one_master_slot();
	missed0 = radiant_api_stats_get()->slots_missed;
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;

	t = t_tx + RADIANT_TRANSFER_SLOT_REPLY_US;
	for (i = 0u; i < 4u; i++) {
		const struct fake_radio_arm *tx;
		uint8_t                      ctrl = 0u;

		/* A slave opens no slot: 0x82, 0x92, 0x82, 0xB2. */
		zassert_equal(RADIANT_TRANSFER_OK,
			      radiant_transfer_ctrl(i, i == 3u, false, &ctrl));
		pay[0] = (uint8_t)i;
		(void)build_peer_frame(frame, ctrl, pay);
		zassert_ok(fake_radio_air_frame(t, frame, AIR_LEN));
		fake_radio_advance_past_frame(t);
		tx = last_arm_of(FAKE_RADIO_ARM_TX);
		zassert_not_null(tx);
		zassert_equal(t + RADIANT_TRANSFER_REPLY_US, tx->t_sync_at,
			      "packet %u: no acknowledgement at +1560", i);
		zassert_equal(radiant_ctrl_reply_for(ctrl), tx->body[BODY_CTRL]);
		fake_radio_advance_past_tx(tx->t_sync_at);
		t = tx->t_sync_at + RADIANT_TRANSFER_NEXT_PACKET_US;
	}
	fake_radio_advance_to(t + 2000u);
	drain();

	zassert_equal(4u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID));
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_RX_FAILED));
	zassert_true(radiant_sched_pending(CH),
		     "the master's next slot was not posted when the burst ended");
	assert_next_broadcast_on_grid(t_tx, missed0);
	end_of_test();
}

/* EVENT_TRANSFER_TX_START is not raised for a one-packet burst
 * (docs/ant-radio-link.md), only for a multi-packet one. */
ZTEST(api, test_a_one_packet_burst_raises_no_tx_start)
{
	uint8_t                      blk[8] = { 0xC1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u };
	uint8_t                      frame[AIR_LEN];
	const struct fake_radio_arm *p0;

	(void)master_with_next_slot_posted();
	zassert_ok(radiant_ant_burst_tx(CH, 8u, blk,
				 RADIANT_ANT_BURST_SEGMENT_START | RADIANT_ANT_BURST_SEGMENT_END));
	p0 = last_tx_with_ctrl(RADIANT_CTRL_ACK_DATA_OPEN);
	zassert_not_null(p0, "the one-packet burst was not armed");
	(void)build_peer_frame(frame,
			       radiant_transfer_reply_ctrl(RADIANT_CTRL_ACK_DATA_OPEN),
			       peer_payload);
	zassert_ok(fake_radio_air_frame(p0->t_sync_at + RADIANT_TRANSFER_OPENER_REPLY_US,
					frame, AIR_LEN));
	fake_radio_advance_past_close(p0->t_sync_at + RADIANT_TRANSFER_SLOT_REPLY_US +
			      RADIANT_TRANSFER_ACK_GUARD_US + 99u);
	drain();

	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED));
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_START));
	end_of_test();
}

static void clear_msglog(void)
{
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;
}

#if defined(RADIANT_TESTS_HAVE_BRIDGE)
/* The blocks_released of channel `ch`'s first `code` event in the log, or
 * 0xFF if there is none. */
static uint8_t channel_event_blocks(uint8_t ch, uint8_t code)
{
	uint32_t i;

	for (i = 0u; i < n_msg && i < MSGLOG_MAX; i++) {
		if (msglog[i].id == (uint8_t)RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
		    msglog[i].len >= 3u && msglog[i].data[0] == ch &&
		    msglog[i].data[1] == (uint8_t)RADIANT_WIRE_MESG_EVENT_ID &&
		    msglog[i].data[2] == code) {
			return msglog[i].blocks_released;
		}
	}
	return 0xFFu;
}

/* The same for the last such event. */
static uint8_t channel_event_blocks_last(uint8_t ch, uint8_t code)
{
	uint32_t i = (n_msg < MSGLOG_MAX) ? n_msg : MSGLOG_MAX;

	while (i-- > 0u) {
		if (msglog[i].id == (uint8_t)RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
		    msglog[i].len >= 3u && msglog[i].data[0] == ch &&
		    msglog[i].data[1] == (uint8_t)RADIANT_WIRE_MESG_EVENT_ID &&
		    msglog[i].data[2] == code) {
			return msglog[i].blocks_released;
		}
	}
	return 0xFFu;
}

/*
 * A TERMINAL DELIVERED LATE FREES ONLY WHAT IT RETURNED.
 *
 * finish() leaves the engine idle before it calls done(), and done() only
 * posts TX_COMPLETED to the event ring, which the event thread (priority 6,
 * below the bridge's 5) drains later. So a host that starts its next burst
 * without waiting for TX_COMPLETED has the new block accepted before the old
 * terminal reaches the bridge. The bridge used to free every buffer the
 * channel held on that terminal, the new burst's included, and the packet
 * after it could overwrite a block the engine was still sending. Here the
 * first transfer (a one-packet burst, or acknowledged data, which holds no
 * buffer at all) completes on air, the drain is held back while burst B's
 * first block is claimed and accepted, and only then is the old terminal
 * delivered through the bridge's own ledger code.
 */
static void late_terminal_keeps_the_next_bursts_block(bool first_is_burst)
{
	const uint8_t blk_a[8] = { 0xA0u, 0xA1u, 0xA2u, 0xA3u, 0xA4u, 0xA5u, 0xA6u, 0xA7u };
	const uint8_t blk_b0[8] = { 0xB0u, 0xB1u, 0xB2u, 0xB3u, 0xB4u, 0xB5u, 0xB6u, 0xB7u };
	const uint8_t blk_b1[8] = { 0xC0u, 0xC1u, 0xC2u, 0xC3u, 0xC4u, 0xC5u, 0xC6u, 0xC7u };
	uint8_t                      frame[AIR_LEN];
	const struct fake_radio_arm *pa;
	const struct fake_radio_arm *p0;
	const struct fake_radio_arm *p1;
	int                          idx_a = -1;
	int                          idx_b0;
	int                          idx_b1;
	radiant_time_t               t_ack;

	zassert_equal(2, bridge_burst_bufs(),
		      "the RadiANT core's bridge keeps two burst buffers");
	(void)master_with_next_slot_posted();
	bridge_ledger_on = true;

	/* Transfer A, on air and acknowledged. Not drained. */
	if (first_is_burst) {
		zassert_ok(bridge_burst_packet(CH, blk_a,
					       RADIANT_ANT_BURST_SEGMENT_START |
						       RADIANT_ANT_BURST_SEGMENT_END,
					       &idx_a));
	} else {
		zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, blk_a));
	}
	pa = last_tx_with_ctrl(RADIANT_CTRL_ACK_DATA_OPEN);
	zassert_not_null(pa, "transfer A was not armed");
	(void)build_peer_frame(frame,
			       radiant_transfer_reply_ctrl(RADIANT_CTRL_ACK_DATA_OPEN),
			       peer_payload);
	zassert_ok(fake_radio_air_frame(pa->t_sync_at + RADIANT_TRANSFER_OPENER_REPLY_US,
					frame, AIR_LEN));
	fake_radio_advance_past_close(pa->t_sync_at + RADIANT_TRANSFER_SLOT_REPLY_US +
				      RADIANT_TRANSFER_ACK_GUARD_US + 99u);
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED),
		      "setup: A's terminal was delivered before the next burst");

	/* Burst B's first block, before A's TX_COMPLETED reaches the bridge:
	 * the engine is idle and takes it. */
	zassert_ok(bridge_burst_packet(CH, blk_b0, RADIANT_ANT_BURST_SEGMENT_START,
				       &idx_b0),
		   "the engine refused a burst started before the last terminal "
		   "was drained");
	zassert_true(idx_b0 != idx_a, "setup: B reused A's buffer");
	zassert_equal(first_is_burst ? 0u : 1u, bridge_burst_free(),
		      "setup: %u buffers free", bridge_burst_free());

	/* A's terminal arrives now. It returns A's block and nothing else. */
	drain();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED),
		      "A did not complete");
	zassert_equal(first_is_burst ? 1u : 0u,
		      channel_event_blocks(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED),
		      "A's terminal reported %u blocks released",
		      channel_event_blocks(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED));
	zassert_true(bridge_burst_owned_by(idx_b0, CH),
		     "A's late TX_COMPLETED freed the buffer burst B is sending from");
	zassert_equal(1u, bridge_burst_free(),
		      "%u buffers free after A's terminal", bridge_burst_free());
	if (first_is_burst) {
		zassert_false(bridge_burst_owned_by(idx_a, CH),
			      "A's own buffer was not returned");
	}

	/* The host's next packet takes the one free buffer and is staged
	 * behind B0, whose buffer is still the engine's and untouched. */
	zassert_ok(bridge_burst_packet(CH, blk_b1, RADIANT_ANT_BURST_SEGMENT_END,
				       &idx_b1));
	zassert_true(idx_b1 != idx_b0,
		     "B's second packet was copied over the block in flight");
	zassert_mem_equal(blk_b0, bridge_burst_block(idx_b0), 8u,
			  "the block in flight was overwritten");
	zassert_equal(0u, bridge_burst_free(), "%u buffers free with B0 and B1 held",
		      bridge_burst_free());

	/* B on air: packet 0 acknowledged at the slot turnaround. */
	p0 = last_tx_with_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0);
	zassert_not_null(p0, "B's packet 0 was not armed");
	zassert_mem_equal(blk_b0, &p0->body[BODY_D0], 8u);
	(void)build_peer_frame(frame,
			       radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0),
			       peer_payload);
	t_ack = p0->t_sync_at + RADIANT_TRANSFER_OPENER_REPLY_US;
	zassert_ok(fake_radio_air_frame(t_ack, frame, AIR_LEN));
	fake_radio_advance_to(t_ack + 200u);
	drain();
	/* B0 came back by NEXT_DATA_BLOCK; B1 is on the air. */
	zassert_false(bridge_burst_owned_by(idx_b0, CH),
		      "B0's NEXT_DATA_BLOCK did not return its buffer");
	zassert_true(bridge_burst_owned_by(idx_b1, CH),
		     "B0's NEXT_DATA_BLOCK returned B1's buffer");
	p1 = last_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ1);
	zassert_not_null(p1, "B's packet 1 was not armed");
	zassert_mem_equal(blk_b1, &p1->body[BODY_D0], 8u);
	(void)build_peer_frame(frame,
			       radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_LAST_SEQ1),
			       peer_payload);
	zassert_ok(fake_radio_air_frame(p1->t_sync_at + RADIANT_TRANSFER_REPLY_US,
					frame, AIR_LEN));
	fake_radio_advance_past_close(p1->t_sync_at + RADIANT_TRANSFER_REPLY_US +
				      RADIANT_TRANSFER_ACK_GUARD_US + 99u);
	drain();

	zassert_equal(2u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED),
		      "B did not complete");
	zassert_equal(1u, channel_event_blocks_last(CH,
						    RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED),
		      "B's terminal did not return exactly its last block");
	zassert_equal(2u, bridge_burst_free(),
		      "%u of 2 buffers free after both transfers", bridge_burst_free());
	end_of_test();
}

ZTEST(api, test_a_late_burst_terminal_frees_only_its_own_block)
{
	late_terminal_keeps_the_next_bursts_block(true);
}

ZTEST(api, test_a_late_acked_data_terminal_frees_no_burst_block)
{
	late_terminal_keeps_the_next_bursts_block(false);
}

/*
 * THE MESSAGE STRUCTS KEEP {id, len, data} AS THEIR FIRST THREE FIELDS.
 *
 * blocks_released was first added between len and data, which turned every
 * positional initialiser out of tree into a pointer-to-uint8_t error
 * (review 2026-12-09). It is last now; this compiles only while it stays so.
 */
ZTEST(api, test_message_structs_take_positional_initialisers)
{
	static const uint8_t body[3] = { 1u, 2u, 3u };
	const struct radiant_ant_msg am = { 0x40u, 3u, body };
	const struct radiant_msg     m = { 0x40u, 3u, body };

	zassert_equal_ptr(body, am.data);
	zassert_equal(0u, am.blocks_released);
	zassert_equal_ptr(body, m.data);
	zassert_equal(0u, m.blocks_released);
}

/* Fill the event ring to the last slot, the terminal reserve included, with
 * another channel's CHANNEL_CLOSED, so the next event the core posts is
 * refused. */
static void fill_event_ring(void)
{
	uint32_t i;

	for (i = 0u; i <= (uint32_t)RADIANT_EVENT_QUEUE_DEPTH; i++) {
		if (radiant_event_post_channel_event(
			    (uint8_t)(CH + 1u),
			    (uint8_t)RADIANT_WIRE_EVENT_CHANNEL_CLOSED) !=
		    RADIANT_EVENT_OK) {
			return;
		}
	}
	zassert_unreachable("setup: the event ring never filled");
}

/* Deliver the filler and forget it, so the log holds only what follows. */
static void drain_and_clear_log(void)
{
	drain();
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;
}

/*
 * A DROPPED NEXT_DATA_BLOCK IS RETURNED AT THE NEXT DRAIN.
 *
 * With the ring full when packet 0 is acknowledged, its NEXT_DATA_BLOCK is
 * refused, but the engine has already handed the block back and moved on to
 * the staged last one. The terminal reports only that last block, so the
 * bridge kept packet 0's buffer until a stack reset (review 2026-12-09).
 * The event module now returns it at the next drain.
 */
ZTEST(api, test_a_dropped_next_data_block_is_released_at_the_next_drain)
{
	const uint8_t blk_0[8] = { 0xD0u, 0xD1u, 0xD2u, 0xD3u, 0xD4u, 0xD5u, 0xD6u, 0xD7u };
	const uint8_t blk_1[8] = { 0xE0u, 0xE1u, 0xE2u, 0xE3u, 0xE4u, 0xE5u, 0xE6u, 0xE7u };
	uint8_t                      frame[AIR_LEN];
	const struct fake_radio_arm *p0;
	const struct fake_radio_arm *p1;
	int                          idx_0;
	int                          idx_1;
	radiant_time_t               t_ack;
	uint32_t                     late0;

	(void)master_with_next_slot_posted();
	bridge_ledger_on = true;

	zassert_ok(bridge_burst_packet(CH, blk_0, RADIANT_ANT_BURST_SEGMENT_START,
				       &idx_0));
	zassert_ok(bridge_burst_packet(CH, blk_1, RADIANT_ANT_BURST_SEGMENT_END,
				       &idx_1));
	zassert_equal(0u, bridge_burst_free(), "setup: %u buffers free",
		      bridge_burst_free());

	/* Packet 0 acknowledged with no room for its NEXT_DATA_BLOCK. */
	late0 = radiant_event_stats_get()->released_late;
	fill_event_ring();
	p0 = last_tx_with_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0);
	zassert_not_null(p0, "packet 0 was not armed");
	(void)build_peer_frame(frame,
			       radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0),
			       peer_payload);
	t_ack = p0->t_sync_at + RADIANT_TRANSFER_OPENER_REPLY_US;
	zassert_ok(fake_radio_air_frame(t_ack, frame, AIR_LEN));
	fake_radio_advance_to(t_ack + 200u);
	zassert_true(bridge_burst_owned_by(idx_0, CH),
		     "setup: packet 0's buffer was freed before the drain");
	drain_and_clear_log();
	zassert_equal(1u, radiant_event_stats_get()->released_late - late0,
		      "setup: packet 0's NEXT_DATA_BLOCK was not dropped");
	zassert_false(bridge_burst_owned_by(idx_0, CH),
		      "the drain did not return packet 0's buffer");
	zassert_true(bridge_burst_owned_by(idx_1, CH),
		     "the drain returned the buffer packet 1 is sending from");

	/* Packet 1 on air and acknowledged: the terminal returns its own. */
	p1 = last_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ1);
	zassert_not_null(p1, "packet 1 was not armed");
	zassert_mem_equal(blk_1, &p1->body[BODY_D0], 8u);
	(void)build_peer_frame(frame,
			       radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_LAST_SEQ1),
			       peer_payload);
	zassert_ok(fake_radio_air_frame(p1->t_sync_at + RADIANT_TRANSFER_REPLY_US,
					frame, AIR_LEN));
	fake_radio_advance_past_close(p1->t_sync_at + RADIANT_TRANSFER_REPLY_US +
				      RADIANT_TRANSFER_ACK_GUARD_US + 99u);
	drain();

	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED),
		      "the burst did not complete");
	zassert_equal(1u, channel_event_blocks(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED),
		      "the terminal reported %u blocks released",
		      channel_event_blocks(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED));
	zassert_equal(2u, bridge_burst_free(), "%u of 2 buffers free",
		      bridge_burst_free());
	end_of_test();
}

/*
 * BOTH BUFFERS' RELEASES DROPPED: THE NEXT DRAIN STILL FREES THEM.
 *
 * The ring stays full from packet 0's acknowledgement to the terminal, so
 * NEXT_DATA_BLOCK and TX_COMPLETED are both refused and the bridge holds both
 * of its buffers. Every later burst would wait a second and fail until a
 * stack reset or an acknowledged transfer on the channel (review 2026-12-09).
 * Draining the ring returns both, and the next burst is accepted at once.
 */
ZTEST(api, test_both_dropped_releases_are_returned_at_the_next_drain)
{
	const uint8_t blk_0[8] = { 0xF0u, 0xF1u, 0xF2u, 0xF3u, 0xF4u, 0xF5u, 0xF6u, 0xF7u };
	const uint8_t blk_1[8] = { 0x90u, 0x91u, 0x92u, 0x93u, 0x94u, 0x95u, 0x96u, 0x97u };
	uint8_t                      frame[AIR_LEN];
	const struct fake_radio_arm *p0;
	const struct fake_radio_arm *p1;
	int                          idx_0;
	int                          idx_1;
	int                          idx_next;
	radiant_time_t               t_ack;
	uint32_t                     late0;

	(void)master_with_next_slot_posted();
	bridge_ledger_on = true;

	zassert_ok(bridge_burst_packet(CH, blk_0, RADIANT_ANT_BURST_SEGMENT_START,
				       &idx_0));
	zassert_ok(bridge_burst_packet(CH, blk_1, RADIANT_ANT_BURST_SEGMENT_END,
				       &idx_1));

	late0 = radiant_event_stats_get()->released_late;
	fill_event_ring();
	p0 = last_tx_with_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0);
	zassert_not_null(p0, "packet 0 was not armed");
	(void)build_peer_frame(frame,
			       radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0),
			       peer_payload);
	t_ack = p0->t_sync_at + RADIANT_TRANSFER_OPENER_REPLY_US;
	zassert_ok(fake_radio_air_frame(t_ack, frame, AIR_LEN));
	fake_radio_advance_to(t_ack + 200u);

	p1 = last_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ1);
	zassert_not_null(p1, "packet 1 was not armed");
	(void)build_peer_frame(frame,
			       radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_LAST_SEQ1),
			       peer_payload);
	zassert_ok(fake_radio_air_frame(p1->t_sync_at + RADIANT_TRANSFER_REPLY_US,
					frame, AIR_LEN));
	fake_radio_advance_past_close(p1->t_sync_at + RADIANT_TRANSFER_REPLY_US +
				      RADIANT_TRANSFER_ACK_GUARD_US + 99u);
	zassert_equal(0u, bridge_burst_free(), "setup: %u buffers free before the drain",
		      bridge_burst_free());

	drain_and_clear_log();
	/* The event module's counters run on across cases: a difference. */
	zassert_equal(2u, radiant_event_stats_get()->released_late - late0,
		      "setup: %u releases were dropped, not both",
		      radiant_event_stats_get()->released_late - late0);
	zassert_equal(2u, bridge_burst_free(), "%u of 2 buffers free after the drain",
		      bridge_burst_free());
	zassert_false(bridge_burst_owned_by(idx_0, CH));
	zassert_false(bridge_burst_owned_by(idx_1, CH));

	zassert_ok(bridge_burst_packet(CH, blk_0,
				       RADIANT_ANT_BURST_SEGMENT_START |
					       RADIANT_ANT_BURST_SEGMENT_END,
				       &idx_next),
		   "the next burst was refused");
	zassert_true(idx_next >= 0, "the next burst got no buffer");
	end_of_test();
}

/* The peer acknowledges burst packet `tx`, and everything about it is over. */
static void ack_burst_packet(const struct fake_radio_arm *tx)
{
	const radiant_time_t t_ack = tx->t_sync_at + RADIANT_TRANSFER_REPLY_US;
	uint8_t              frame[AIR_LEN];

	(void)build_peer_frame(frame,
			       radiant_transfer_reply_ctrl(tx->body[BODY_CTRL]),
			       peer_payload);
	zassert_ok(fake_radio_air_frame(t_ack, frame, AIR_LEN));
	fake_radio_advance_to(t_ack + 200u);
	drain();
}

/*
 * A slave searches for DEVNUM and the host sends it a burst's first block
 * alone. The block is acknowledged (by the master, or by anyone who forges
 * 15 bytes), so the engine waits for the next one, and the pump has put a scan
 * chunk in the channel's slot meanwhile. Both bridge buffers are free.
 */
static void searching_burst_awaits_its_next_block(uint8_t timeout)
{
	static const uint8_t         blk[8] = { 0xC1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u };
	const struct fake_radio_arm *p0;
	int                          idx;

	zassert_ok(radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_ok(radiant_ant_channel_assign(CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 0u, 0u));
	zassert_ok(radiant_ant_channel_id_set(CH, DEVNUM, DEVTYPE, TRANSTYPE));
	zassert_ok(radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_ok(radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_ok(radiant_ant_channel_search_timeout_set(CH, timeout));
	zassert_ok(radiant_ant_channel_open(CH));
	bridge_ledger_on = true;

	zassert_ok(bridge_burst_packet(CH, blk, RADIANT_ANT_BURST_SEGMENT_START, &idx));
	p0 = last_tx_with_ctrl(RADIANT_CTRL_BURST_SEQ0);
	zassert_not_null(p0, "setup: packet 0 was not armed");
	ack_burst_packet(p0);
	zassert_equal(2u, bridge_burst_free(),
		      "setup: packet 0's block did not come back");
	api_housekeep_passes();
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH));
	(void)armed_search_window();
}

/*
 * THE SECOND BLOCK OF A BURST ON THE SWEEP'S CARRIER DOES NOT STRAND THE SWEEP.
 *
 * As test_a_burst_on_the_sweep_carrier_does_not_strand_the_sweep, one block
 * later (security review 2026-12-26): the next block replaced the scan chunk
 * posted between the two, but only a transfer's first block ended the sweep's
 * hold on the slot. The acknowledgement then went to the search, the transfer
 * hung, and no channel of the device got a receive window again.
 */
ZTEST(api, test_a_bursts_next_block_on_the_sweep_carrier_does_not_strand_the_sweep)
{
	static const uint8_t         blk[8] = { 0xD1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u };
	const struct fake_radio_arm *p1;
	int                          idx;

	searching_burst_awaits_its_next_block(RADIANT_CHANNEL_SEARCH_INFINITE);

	zassert_ok(bridge_burst_packet(CH, blk, RADIANT_ANT_BURST_SEGMENT_END, &idx));
	p1 = last_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ1);
	zassert_not_null(p1, "the second block was not armed");
	ack_burst_packet(p1);

	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED),
		      "the acknowledged burst did not complete");
	zassert_equal(2u, bridge_burst_free(), "%u of 2 buffers free",
		      bridge_burst_free());
	/* And the search goes on. */
	api_housekeep_passes();
	(void)armed_search_window();
	end_of_test();
}

/* The search's 2.5 s run out: to `before_us` short of its deadline. */
static void run_to_search_deadline(uint32_t before_us)
{
	const radiant_time_t end = radiant_channel_search_deadline(CH) - before_us;

	run_virtual_us(end - radiant_radio_now() - 50000u);
	fake_radio_advance_to(end);
	drain();
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH),
		      "setup: the search ended early");
}

/* TX_FAILED, then RX_SEARCH_TIMEOUT, then CHANNEL_CLOSED, once each: a host
 * reopens or unassigns on the last. */
static void expect_transfer_ended_before_the_close(uint8_t blocks)
{
	int32_t failed = index_of_channel_event(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED);
	int32_t timeout = index_of_channel_event(CH, RADIANT_WIRE_EVENT_RX_SEARCH_TIMEOUT);
	int32_t closed = index_of_channel_event(CH, RADIANT_WIRE_EVENT_CHANNEL_CLOSED);

	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "the search timeout closed the channel over a live transfer");
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_RX_SEARCH_TIMEOUT));
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_CHANNEL_CLOSED));
	zassert_true(failed >= 0 && failed < timeout && timeout < closed,
		     "order: failed %d, timeout %d, closed %d", failed, timeout, closed);
	zassert_equal(blocks,
		      channel_event_blocks(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	zassert_equal(2u, bridge_burst_free(), "%u of 2 buffers free",
		      bridge_burst_free());
}

/*
 * A SEARCH THAT TIMES OUT ENDS THE CHANNEL'S TRANSFER FIRST.
 *
 * The engine still held the block when the channel closed; a host that reopened
 * on CHANNEL_CLOSED, as most do, re-initialised the engine over it, and the
 * bridge lost one of its two buffers until a stack reset (security review
 * 2026-12-26).
 */
ZTEST(api, test_a_search_timeout_ends_a_burst_with_a_block_in_hand)
{
	static const uint8_t blk[8] = { 0xD1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u };
	int                  idx;

	searching_burst_awaits_its_next_block(1u); /* 2.5 s */
	run_to_search_deadline(1u);
	/* The second block, packet 1 armed but not yet on the air. */
	zassert_ok(bridge_burst_packet(CH, blk, RADIANT_ANT_BURST_SEGMENT_END, &idx));
	fake_radio_advance(2u);
	api_housekeep_passes();
	fake_radio_advance(1000u);
	drain();

	expect_transfer_ended_before_the_close(1u);
	zassert_ok(radiant_ant_channel_open(CH), "the reopen was refused");
	fake_radio_advance(1000u);
	drain();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	end_of_test();
}

/* The same with the engine waiting for the host's next block, which no
 * watchdog ends. The scan chunk still in the slot holds the close back for a
 * moment; a burst offered then is refused, since the channel is leaving. */
ZTEST(api, test_a_search_timeout_ends_a_burst_that_waits_for_a_block)
{
	static const uint8_t blk[8] = { 0xE1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u };
	int                  idx;

	searching_burst_awaits_its_next_block(1u); /* 2.5 s */
	run_to_search_deadline(1u);
	(void)armed_search_window();
	fake_radio_advance(2u);
	api_housekeep_passes();
	drain();
	zassert_equal(RADIANT_CH_STATE_CLOSING, radiant_channel_state_get(CH),
		      "setup: no chunk held the close back");
	zassert_not_equal(RADIANT_WIRE_RESPONSE_NO_ERROR,
			  bridge_burst_packet(CH, blk, RADIANT_ANT_BURST_SEGMENT_START,
					      &idx),
			  "a closing channel took a burst");
	run_virtual_us(1000000u);

	expect_transfer_ended_before_the_close(0u);
	end_of_test();
}
#endif /* RADIANT_TESTS_HAVE_BRIDGE */

#if defined(CONFIG_RADIANT_CRC_REPAIR)
/* One tracked-window frame of `ctrl`, one payload bit off the CRC it carries,
 * so the repair path recovers it. Returns once the window has ended.
 * `trans_type` is the frame's own transmission type (body byte 0). */
static void air_one_bit_off_tt(uint16_t dev, uint8_t ctrl, uint8_t trans_type)
{
	const struct fake_radio_arm *w;
	struct fake_radio_air        a;
	uint16_t                     crc;

	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(w, "setup: no tracked window armed");
	zassert_false(w->terminated, "setup: the tracked window had already ended");

	fake_radio_air_init(&a);
	a.t_sync = w->t_open + ((w->t_close - w->t_open) / 2u);
	a.len = build_peer_frame_for(a.bytes, dev, ctrl, peer_payload);
	a.bytes[5] = trans_type;
	crc = radiant_crc16(RADIANT_CRC_INIT, a.bytes, a.len);
	a.bytes[9] ^= 0x01u;            /* payload byte d2, bit 0 */
	a.crc_bad = true;
	a.crc_rx_set = true;
	a.crc_rx = crc;
	zassert_ok(fake_radio_air_add(&a));

	fake_radio_advance_to(a.t_sync + RADIANT_TRANSFER_REPLY_US + 1000u);
	drain();
}

/* As aired by air_device() during the acquisition: transmission type 5. */
static void air_one_bit_off(uint16_t dev, uint8_t ctrl)
{
	air_one_bit_off_tt(dev, ctrl, 5u);
}

static radiant_time_t air_clean_tt(uint16_t dev, uint8_t dev_type, uint8_t ctrl,
				   uint8_t trans_type);
static void drop_to_search(uint8_t ch);

/* Tracking `dev`, and its payload heard clean once: a repaired frame with the
 * same payload is then vouched for (radiant_crc_repair_agrees()). */
static void acquire_and_learn_of_type(uint8_t type, uint16_t *dev)
{
	open_and_acquire_slave_of_type(type, dev);
	run_housekeeping();
	(void)air_clean_tt(*dev, 0x0Bu, RADIANT_CTRL_BROADCAST, 5u);
}

static void acquire_and_learn(uint16_t *dev)
{
	acquire_and_learn_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
				  dev);
}

/*
 * The one BROADCAST_DATA in the log, or NULL if there is not exactly one.
 * data[0] is the channel and data[1..8] the payload.
 */
static const struct msg_rec *only_bcast(void)
{
	const struct msg_rec *hit = NULL;
	uint32_t              i;

	for (i = 0u; i < n_msg && i < MSGLOG_MAX; i++) {
		if (msglog[i].id != (uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID) {
			continue;
		}
		if (hit != NULL) {
			return NULL;
		}
		hit = &msglog[i];
	}
	return hit;
}

/*
 * A repaired broadcast reaches the host, with the repaired payload, and the
 * slot raises no RX_FAIL. Until 2026-11-18 api_tracked_frame() posted the
 * original HAL event, still CRC_FAIL, and radiant_event_post_rx()'s CRC gate
 * dropped it: the counter rose, the host saw nothing at all - neither data nor
 * RX_FAIL (archive/benchmarks/2026-11-18-power-g1-diag, "Defect").
 */
static void test_a_repaired_broadcast_reaches_the_host_run(void)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	const struct msg_rec           *m;
	uint16_t dev;
	uint32_t repaired;
	uint32_t dropped;
	uint32_t posted;

	acquire_and_learn(&dev);
	clear_msglog();

	repaired = s->crc_repaired;
	dropped = s->rx_dropped;
	posted = s->rx_posted;
	air_one_bit_off(dev, RADIANT_CTRL_BROADCAST);

	zassert_equal(repaired + 1u, s->crc_repaired,
		      "setup: the frame was not repaired (refuted %u, "
		      "unrepairable %u)", (unsigned)s->crc_repair_refuted,
		      (unsigned)s->crc_unrepairable);
	zassert_equal(dropped, s->rx_dropped,
		      "the event queue refused the repaired frame");
	zassert_equal(posted + 1u, s->rx_posted,
		      "the repaired frame was not queued for the host");
	m = only_bcast();
	zassert_not_null(m, "the repaired broadcast did not reach the host "
			    "exactly once (%u messages)", (unsigned)n_msg);
	zassert_equal(CH, m->data[0]);
	zassert_mem_equal(peer_payload, &m->data[1], 8u,
			  "the host got the payload as received, not as repaired");
	zassert_equal(1u, count_bcast_from(dev),
		      "the repaired broadcast went up under the wrong ID");
	zassert_equal(0u, count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL),
		      "RX_FAIL for a slot whose frame was repaired");

	end_of_test();
}

ZTEST(api, test_a_repaired_broadcast_reaches_the_host)
{
	api_long_match();
	test_a_repaired_broadcast_reaches_the_host_run();
}

/* The shipping short match (ADR 0022): the same scenario through one
 * wild_last search window (backend drift item 7 review). */
ZTEST(api, test_a_repaired_broadcast_reaches_the_host_short_match)
{
	zassert_true(radiant_radio_caps_get()->filter_wildcard_dev);
	test_a_repaired_broadcast_reaches_the_host_run();
}

/*
 * The negative: a repair the sanity checks refute is not delivered. The
 * sender's frame carries transmission type 6 against the 5 the channel
 * acquired. The address match cannot see byte 0 of the body, so a repaired
 * frame whose transmission type disagrees is taken as a mis-repair, counted
 * in crc_repair_refuted. (A clean frame like it is dropped too, as another
 * sensor's, and counted in rx_ttype_mismatch instead: the cases after
 * air_clean_tt() below.)
 */
ZTEST(api, test_a_refuted_repair_is_not_delivered)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	uint16_t dev;
	uint32_t repaired;
	uint32_t refuted;
	uint32_t posted;
	uint32_t dropped;

	api_long_match();

	acquire_and_learn(&dev);
	clear_msglog();

	repaired = s->crc_repaired;
	refuted = s->crc_repair_refuted;
	posted = s->rx_posted;
	dropped = s->rx_dropped;
	air_one_bit_off_tt(dev, RADIANT_CTRL_BROADCAST, 6u);

	zassert_equal(refuted + 1u, s->crc_repair_refuted,
		      "the transmission-type refutation did not fire "
		      "(repaired %u -> %u, unrepairable %u)", (unsigned)repaired,
		      (unsigned)s->crc_repaired, (unsigned)s->crc_unrepairable);
	zassert_equal(repaired, s->crc_repaired,
		      "a refuted repair was counted as delivered");
	zassert_equal(posted, s->rx_posted, "a refuted repair was queued");
	zassert_equal(dropped, s->rx_dropped,
		      "a refuted repair reached the event queue at all");
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "a refuted repair reached the host");

	end_of_test();
}

/*
 * A CRC-repaired frame is never acknowledged on air nor delivered as
 * acknowledged data (review 2026-10-31, A5-2 / O2 SF-3). An ACK ends the
 * sender's own failure report on a payload that may be a mis-repair; the
 * sender of an un-ACKed packet learns of it and can resend, so repair has
 * nothing to recover there. The broadcast control proves the repair path is
 * live in this image at all.
 */
ZTEST(api, test_a_repaired_acknowledged_frame_is_neither_acked_nor_delivered)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	uint8_t  reply = radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);
	uint16_t dev;
	uint32_t repaired;
	uint32_t refuted;
	uint32_t replies;

	api_long_match();

	acquire_and_learn_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE, &dev);

	/* Control: a broadcast one bit off is repaired. */
	repaired = s->crc_repaired;
	air_one_bit_off(dev, RADIANT_CTRL_BROADCAST);
	zassert_equal(repaired + 1u, s->crc_repaired,
		      "control: the repair path is not live in this image "
		      "(repaired %u -> %u, refuted %u, unrepairable %u)",
		      (unsigned)repaired, (unsigned)s->crc_repaired,
		      (unsigned)s->crc_repair_refuted,
		      (unsigned)s->crc_unrepairable);

	/* The subject: acknowledged data one bit off. */
	refuted = s->crc_repair_refuted;
	replies = count_tx_with_ctrl(reply);
	air_one_bit_off(dev, RADIANT_CTRL_BURST_LAST_SEQ0);

	zassert_equal(replies, count_tx_with_ctrl(reply),
		      "a repaired acknowledged frame was ACKed on air");
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "a repaired acknowledged frame reached the host");
	zassert_equal(refuted + 1u, s->crc_repair_refuted,
		      "the refusal was not counted");

	end_of_test();
}

/*
 * A repair nothing vouches for is refused, and counted apart: on a channel that
 * has heard no clean frame since it acquired, and again after a close and a new
 * open, whatever it had learned. A repaired frame does not vouch for itself:
 * the second one is refused as the first was.
 */
ZTEST(api, test_a_repair_without_a_clean_frame_to_compare_is_refused)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	uint16_t dev;
	uint32_t repaired = s->crc_repaired;
	uint32_t unproven = s->crc_repair_unproven;
	uint32_t missed;

	api_long_match();

	open_and_acquire_slave(&dev);
	run_housekeeping();
	clear_msglog();
	missed = s->slots_missed;
	air_one_bit_off(dev, RADIANT_CTRL_BROADCAST);
	air_one_bit_off(dev, RADIANT_CTRL_BROADCAST);
	zassert_equal(unproven + 2u, s->crc_repair_unproven);
	zassert_equal(repaired, s->crc_repaired);
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "a refused repair reached the host");
	zassert_true(s->slots_missed > missed, "a refused repair counted as heard");

	/* Vouched for, once heard clean. */
	(void)air_clean_tt(dev, 0x0Bu, RADIANT_CTRL_BROADCAST, 5u);
	air_one_bit_off(dev, RADIANT_CTRL_BROADCAST);
	zassert_equal(repaired + 1u, s->crc_repaired);

	/* The same sensor again after a close: nothing is left of it. */
	zassert_ok(radiant_ant_channel_close(CH));
	zassert_ok(radiant_ant_channel_unassign(CH));
	open_and_acquire_slave(&dev);
	run_housekeeping();
	unproven = s->crc_repair_unproven;
	air_one_bit_off(dev, RADIANT_CTRL_BROADCAST);
	zassert_equal(unproven + 1u, s->crc_repair_unproven,
		      "the history outlived the channel");
	zassert_equal(repaired + 1u, s->crc_repaired);

	end_of_test();
}

/* The same after a loss: the channel went back to search and found its sensor
 * again, which may be another one with that number. */
ZTEST(api, test_a_repair_after_a_loss_has_nothing_to_compare)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	const struct fake_radio_arm    *w;
	uint16_t dev;
	uint32_t repaired;
	uint32_t unproven;

	api_long_match();

	acquire_and_learn(&dev);
	repaired = s->crc_repaired;
	unproven = s->crc_repair_unproven;
	air_one_bit_off(dev, RADIANT_CTRL_BROADCAST);
	zassert_equal(repaired + 1u, s->crc_repaired, "control: not repaired");

	drop_to_search(CH);
	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));
	air_one_bit_off(dev, RADIANT_CTRL_BROADCAST);
	zassert_equal(repaired + 1u, s->crc_repaired);
	zassert_equal(unproven + 1u, s->crc_repair_unproven);

	end_of_test();
}

/* Sensor `dev` handed off onto CH, assigned and closed, which then tracks it
 * without an open or an acquisition of this adapter's. Its first frame, one bit
 * off, carries the payload the sensor before it was heard with: only that
 * sensor's history could vouch for it. */
static void first_repair_after_a_handoff_is_refused(uint16_t dev)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	const struct radiant_profile_handoff h = {
		.device_number = dev,
		.period = RADIANT_CHANNEL_PERIOD_ANT_PLUS,
		.phase = RADIANT_PROFILE_HANDOFF_PHASE_DEN / 2u,
		.device_type = 0x0Bu,
		.trans_type = 5u,
		.clock_accuracy = RADIANT_PROFILE_HANDOFF_CLK_30PPM,
	};
	uint32_t repaired = s->crc_repaired;
	uint32_t unproven = s->crc_repair_unproven;
	uint32_t acquired = s->acquired;

	zassert_equal(RADIANT_CH_OK,
		      radiant_profile_handoff_apply(CH, &h, radiant_radio_now(),
						    radiant_radio_now()));
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));
	clear_msglog();
	air_one_bit_off(dev, RADIANT_CTRL_BROADCAST);
	zassert_equal(acquired, s->acquired, "setup: acquired, not handed off");
	zassert_equal(repaired, s->crc_repaired,
		      "judged by the pages of the sensor before it");
	zassert_equal(unproven + 1u, s->crc_repair_unproven);
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID));

	/* It is the history that was missing: heard clean, the same is repaired. */
	(void)air_clean_tt(dev, 0x0Bu, RADIANT_CTRL_BROADCAST, 5u);
	air_one_bit_off(dev, RADIANT_CTRL_BROADCAST);
	zassert_equal(repaired + 1u, s->crc_repaired);
}

ZTEST(api, test_a_handoff_onto_a_closed_channel_has_nothing_to_compare)
{
	uint16_t dev;

	api_long_match();

	acquire_and_learn(&dev);
	zassert_ok(radiant_ant_channel_close(CH));
	drain();
	first_repair_after_a_handoff_is_refused((uint16_t)(dev + 1u));
	end_of_test();
}

/* A search that times out closes the channel without radiant_ant_channel_close(). */
ZTEST(api, test_a_handoff_after_a_search_timeout_has_nothing_to_compare)
{
	uint16_t dev;

	api_long_match();

	acquire_and_learn(&dev);
	zassert_ok(radiant_ant_channel_search_timeout_set(CH, 1u)); /* 2.5 s */
	zassert_ok(radiant_ant_channel_low_priority_rx_search_timeout_set(CH, 0u));
	drop_to_search(CH);
	/* The search starts at the next slot, 2 s ahead: drop_to_search() misses
	 * eight slots without waiting for them. */
	run_virtual_us(6000000u);
	zassert_equal(RADIANT_CH_STATE_ASSIGNED, radiant_channel_state_get(CH),
		      "setup: the search did not time out");
	first_repair_after_a_handoff_is_refused((uint16_t)(dev + 1u));
	end_of_test();
}
#endif /* CONFIG_RADIANT_CRC_REPAIR */

/*
 * One CLEAN frame in the current tracked window: device `dev` of `dev_type`,
 * control byte `ctrl`, transmission type `trans_type` (body byte 0). Aired a
 * quarter into the window, off the predicted slot at its centre, so a
 * re-anchor on it is visible in radiant_channel_next_slot(). Returns its
 * t_sync once the window and any reply have run.
 */
static radiant_time_t air_clean_tt(uint16_t dev, uint8_t dev_type, uint8_t ctrl,
				   uint8_t trans_type)
{
	const struct fake_radio_arm *w;
	uint8_t                      frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t                      len;
	radiant_time_t               t;
	radiant_time_t               until;

	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(w, "setup: no tracked window armed");
	zassert_false(w->terminated, "setup: the tracked window had already ended");

	len = fake_radio_build_ant_frame(frame, dev, dev_type, trans_type,
					 peer_payload);
	frame[6] = ctrl;
	t = w->t_open + ((w->t_close - w->t_open) / 4u);
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_air_frame(t, frame, len),
		      "could not put device %u on the air", (unsigned int)dev);

	until = t + RADIANT_TRANSFER_SLOT_REPLY_US + 1000u;
	if (until < w->t_close + 1000u) {
		until = w->t_close + 1000u;
	}
	fake_radio_advance_to(until);
	drain();
	return t;
}

/*
 * Hardening (TODO.md): the address match covers device number and type only,
 * and ANT+ puts device-number bits 16-19 in the transmission type's upper
 * nibble. A clean frame of type 6 on a channel that acquired its sensor at 5
 * is another sensor sharing the low 16 bits: it must not reach the host, be
 * answered on air, or re-anchor the slot, and the slot is a miss. Until
 * 2026-11-24 only a CRC-repaired frame was checked; this one went up under the
 * channel's ID. The type-5 frame after it is the control.
 */
static void test_a_clean_frame_of_another_transmission_type_is_dropped_run(void)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	uint8_t        buf[8];
	uint16_t       dev;
	uint32_t       foreign;
	uint32_t       posted;
	uint32_t       missed;
	uint32_t       sent;
	radiant_time_t t;

	/* Bidirectional, with a host write pending, so a frame taken as the
	 * master's would be answered with a 0x02 in its reply window. */
	open_and_acquire_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE, &dev);
	run_housekeeping();
	memcpy(buf, bcast_payload, sizeof(buf));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_broadcast_message_tx(CH, 8u, buf));
	drain();
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;

	foreign = s->rx_ttype_mismatch;
	posted = s->rx_posted;
	missed = s->slots_missed;
	sent = count_tx_with_ctrl(RADIANT_CTRL_SLAVE_BROADCAST);

	t = air_clean_tt(dev, 0x0Bu, RADIANT_CTRL_BROADCAST, 6u);

	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "another sensor's frame reached the host under this "
		      "channel's ID");
	zassert_equal(posted, s->rx_posted, "the type-6 frame was queued");
	zassert_equal(sent, count_tx_with_ctrl(RADIANT_CTRL_SLAVE_BROADCAST),
		      "another sensor's frame was answered on air");
	zassert_not_equal(t + PERIOD_US, radiant_channel_next_slot(CH),
			  "another sensor's frame re-anchored the slot clock");
	zassert_equal(missed + 1u, s->slots_missed,
		      "a window that heard only another sensor was not a miss");
	zassert_equal(1u, count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL),
		      "the foreign-only window raised no RX_FAIL");
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));
	zassert_equal(foreign + 1u, s->rx_ttype_mismatch,
		      "the type-6 frame was not counted as another sensor's");

	/* Control: the acquired sensor, type 5, in the next window. */
	t = air_clean_tt(dev, 0x0Bu, RADIANT_CTRL_BROADCAST, 5u);

	zassert_equal(foreign + 1u, s->rx_ttype_mismatch,
		      "control: the acquired sensor's frame was counted foreign");
	zassert_equal(1u, count_bcast_from(dev),
		      "control: the acquired sensor's frame did not reach the host");
	zassert_equal(sent + 1u, count_tx_with_ctrl(RADIANT_CTRL_SLAVE_BROADCAST),
		      "control: the slave broadcast did not go out");
	zassert_equal(t + PERIOD_US, radiant_channel_next_slot(CH),
		      "control: the acquired sensor's frame did not re-anchor");

	end_of_test();
}

ZTEST(api, test_a_clean_frame_of_another_transmission_type_is_dropped)
{
	api_long_match();
	test_a_clean_frame_of_another_transmission_type_is_dropped_run();
}

ZTEST(api, test_a_clean_frame_of_another_transmission_type_is_dropped_short_match)
{
	zassert_true(radiant_radio_caps_get()->filter_wildcard_dev);
	test_a_clean_frame_of_another_transmission_type_is_dropped_run();
}

/*
 * The sensor left and a neighbour with the same low 16 bits and device type
 * stayed: every window hears only the neighbour. Counted as heard, those
 * frames would hold the channel in TRACKING forever on a sensor that is gone;
 * as misses, eight of them return it to search (RX_FAIL_GO_TO_SEARCH).
 */
ZTEST(api, test_only_another_sensors_frames_send_the_channel_back_to_search)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	uint16_t dev;
	uint32_t foreign;
	uint32_t i;

	open_and_acquire_slave(&dev);
	run_housekeeping();
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;
	foreign = s->rx_ttype_mismatch;

	for (i = 0u; i < 16u &&
		     radiant_channel_state_get(CH) == RADIANT_CH_STATE_TRACKING;
	     i++) {
		(void)air_clean_tt(dev, 0x0Bu, RADIANT_CTRL_BROADCAST, 6u);
	}

	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH),
		      "%u windows of another sensor's frames kept the channel "
		      "tracking", (unsigned int)i);
	zassert_equal(1u, count_channel_events(CH,
			(uint8_t)RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH));
	zassert_equal(i, s->rx_ttype_mismatch - foreign,
		      "a window did not hear exactly the foreign frame");
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "another sensor's frame reached the host");

	end_of_test();
}

/*
 * A tracked window counts as heard only after a decode (A1). A clean frame on
 * the tracked address whose control byte does not decode (0x0B: bits 2:0 are
 * not 010) or decodes to no message kind (0x2A: the slot bit with b5 and no
 * b7, never transmitted) is not the sensor: no host message, no re-anchor, and
 * the window is a miss with its RX_FAIL. Until 2026-11-25 the first counted as
 * heard (a matched address and a valid CRC were taken as enough) and the
 * second re-anchored the slot clock on the slot bit alone. The broadcast after
 * it is the control.
 */
static void tracked_bad_ctrl_is_a_miss(uint8_t ctrl)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	uint16_t       dev;
	uint32_t       undecoded;
	uint32_t       missed;
	radiant_time_t t;

	open_and_acquire_slave(&dev);
	run_housekeeping();
	clear_msglog();
	undecoded = s->rx_undecoded;
	missed = s->slots_missed;

	t = air_clean_tt(dev, 0x0Bu, ctrl, 5u);

	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID) +
				  count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID) +
				  count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID),
		      "ctrl 0x%02x: the frame reached the host", ctrl);
	zassert_not_equal(t + PERIOD_US, radiant_channel_next_slot(CH),
			  "ctrl 0x%02x re-anchored the slot clock", ctrl);
	zassert_equal(missed + 1u, s->slots_missed,
		      "ctrl 0x%02x: the window was counted heard", ctrl);
	zassert_equal(1u, count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL),
		      "ctrl 0x%02x: the window raised no RX_FAIL", ctrl);
	zassert_equal(undecoded + 1u, s->rx_undecoded,
		      "ctrl 0x%02x was not counted undecoded", ctrl);
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));

	/* Control: the sensor's broadcast is heard and re-anchors. */
	t = air_clean_tt(dev, 0x0Bu, RADIANT_CTRL_BROADCAST, 5u);
	zassert_equal(1u, count_bcast_from(dev),
		      "control: the broadcast did not reach the host");
	zassert_equal(t + PERIOD_US, radiant_channel_next_slot(CH),
		      "control: the broadcast did not re-anchor");
	zassert_equal(undecoded + 1u, s->rx_undecoded);

	end_of_test();
}

ZTEST(api, test_a_clean_frame_that_does_not_decode_is_a_miss)
{
	/* 0x0C, not 0x0B: bits 1:0 are don't-care on receive (a Garmin
	 * Varia's ack sets bit 0, a legacy HR strap clears bit 1), so 0x0B is
	 * a legal broadcast now. Bit 2 set is still undecodable. */
	tracked_bad_ctrl_is_a_miss(0x0Cu);
}

ZTEST(api, test_a_tracked_slave_does_not_re_anchor_on_an_unknown_opener)
{
	tracked_bad_ctrl_is_a_miss(0x2Au);
}

/* Windows that hear only undecodable frames add up to RX_FAIL_GO_TO_SEARCH,
 * as windows hearing only another sensor do. */
ZTEST(api, test_only_undecodable_frames_send_the_channel_back_to_search)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	uint16_t dev;
	uint32_t undecoded;
	uint32_t i;

	open_and_acquire_slave(&dev);
	run_housekeeping();
	clear_msglog();
	undecoded = s->rx_undecoded;

	for (i = 0u; i < 16u &&
		     radiant_channel_state_get(CH) == RADIANT_CH_STATE_TRACKING;
	     i++) {
		(void)air_clean_tt(dev, 0x0Bu, 0x0Cu, 5u);
	}

	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH),
		      "%u windows of undecodable frames kept the channel "
		      "tracking", (unsigned int)i);
	zassert_equal(1u, count_channel_events(CH,
			(uint8_t)RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH));
	/* Every window heard its frame and judged it: the misses are the
	 * frames', not windows the slot clock walked away from. */
	zassert_equal(i, s->rx_undecoded - undecoded,
		      "a window did not hear exactly the undecodable frame");

	end_of_test();
}

#if defined(CONFIG_RADIANT_CRC_REPAIR)
/*
 * The other half of A1: a bad frame does not undo a good one. A broadcast one
 * bit off, repaired, then a clean undecodable frame in the same tracked window
 * (a CRC failure does not end the window, so both are heard): the window keeps
 * the repaired frame's heard mark (api_sched_rx() puts back what the window
 * had) and raises no RX_FAIL. rx_undecoded proves the second frame was heard.
 */
ZTEST(api, test_a_bad_frame_after_a_repaired_one_keeps_the_window_heard)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	const struct fake_radio_arm    *w;
	struct fake_radio_air           a;
	uint8_t                         frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t                         len;
	uint16_t                        crc;
	uint16_t                        dev;
	uint32_t                        repaired;
	uint32_t                        undecoded;
	uint32_t                        missed;

	api_long_match();

	acquire_and_learn(&dev);
	clear_msglog();
	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(w, "setup: no tracked window armed");
	zassert_false(w->terminated, "setup: the tracked window had already ended");
	zassert_true(w->t_close - w->t_open >= 400u,
		     "setup: the window (%u us) is too short for two frames",
		     (unsigned int)(w->t_close - w->t_open));

	repaired = s->crc_repaired;
	undecoded = s->rx_undecoded;
	missed = s->slots_missed;

	/* The repaired broadcast, early in the window. */
	fake_radio_air_init(&a);
	a.t_sync = w->t_open + ((w->t_close - w->t_open) / 8u);
	a.len = build_peer_frame_for(a.bytes, dev, RADIANT_CTRL_BROADCAST,
				     peer_payload);
	crc = radiant_crc16(RADIANT_CRC_INIT, a.bytes, a.len);
	a.bytes[9] ^= 0x01u;
	a.crc_bad = true;
	a.crc_rx_set = true;
	a.crc_rx = crc;
	zassert_ok(fake_radio_air_add(&a));

	/* The undecodable frame, late in the same window. */
	len = fake_radio_build_ant_frame(frame, dev, 0x0Bu, 5u, peer_payload);
	frame[6] = 0x0Cu; /* bit 2 set: undecodable on receive */
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(w->t_open + ((w->t_close - w->t_open) *
							7u / 8u),
					   frame, len));

	fake_radio_advance_to(w->t_close + RADIANT_TRANSFER_REPLY_US + 1000u);
	drain();

	zassert_equal(repaired + 1u, s->crc_repaired,
		      "setup: the broadcast was not repaired");
	zassert_equal(undecoded + 1u, s->rx_undecoded,
		      "setup: the undecodable frame was not heard in the window");
	zassert_equal(missed, s->slots_missed,
		      "the undecodable frame undid the repaired frame's heard mark");
	zassert_equal(0u, count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL),
		      "RX_FAIL for a window that heard a repaired broadcast");
	zassert_equal(1u, count_bcast_from(dev));

	end_of_test();
}
#endif /* CONFIG_RADIANT_CRC_REPAIR */

/*
 * Acknowledged data of another transmission type: an ACK on air would end the
 * other sensor's own failure report for a message this node then drops (or,
 * before the fix, delivered as this channel's). Type 5 is the control.
 */
static void test_a_clean_ack_of_another_transmission_type_is_not_acked_run(void)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	uint8_t  reply = radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);
	uint16_t dev;
	uint32_t foreign;
	uint32_t replies;

	open_and_acquire_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE, &dev);
	run_housekeeping();
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;

	foreign = s->rx_ttype_mismatch;
	replies = count_tx_with_ctrl(reply);
	(void)air_clean_tt(dev, 0x0Bu, RADIANT_CTRL_BURST_LAST_SEQ0, 6u);

	zassert_equal(replies, count_tx_with_ctrl(reply),
		      "another sensor's acknowledged data was ACKed on air");
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "another sensor's acknowledged data reached the host");
	zassert_equal(foreign + 1u, s->rx_ttype_mismatch);

	/* Control: the acquired sensor's acknowledged data is ACKed and
	 * delivered. */
	(void)air_clean_tt(dev, 0x0Bu, RADIANT_CTRL_BURST_LAST_SEQ0, 5u);

	zassert_equal(replies + 1u, count_tx_with_ctrl(reply),
		      "control: the acquired sensor's acknowledged data was "
		      "not ACKed");
	zassert_equal(1u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "control: the acquired sensor's acknowledged data did not "
		      "reach the host");
	zassert_equal(foreign + 1u, s->rx_ttype_mismatch);

	end_of_test();
}

ZTEST(api, test_a_clean_ack_of_another_transmission_type_is_not_acked)
{
	api_long_match();
	test_a_clean_ack_of_another_transmission_type_is_not_acked_run();
}

ZTEST(api, test_a_clean_ack_of_another_transmission_type_is_not_acked_short_match)
{
	zassert_true(radiant_radio_caps_get()->filter_wildcard_dev);
	test_a_clean_ack_of_another_transmission_type_is_not_acked_run();
}

/*
 * Slot-opener gate (TODO.md, "Acquisition and re-anchor accept any control
 * byte"). A tracked slave hearing a slave reply (0x02) or an ACK (0xE2) in its
 * window must not re-anchor on it: that frame sits 2.19 ms into the master's
 * period, so anchoring there walks the grid. The window still counts as heard
 * (the master transmitted that period), so there is no RX_FAIL. A 0x0A is the
 * control and re-anchors as before.
 */
ZTEST(api, test_a_tracked_slave_does_not_re_anchor_on_a_reply_or_an_ack)
{
	static const uint8_t ctrls[] = {
		RADIANT_CTRL_SLAVE_BROADCAST,
		RADIANT_CTRL_ACK_LAST_SEQ0,
	};
	const struct radiant_api_stats *s = radiant_api_stats_get();
	uint16_t       dev;
	uint32_t       missed;
	radiant_time_t t;
	radiant_time_t t_pred;
	radiant_time_t t_next;

	open_and_acquire_slave(&dev);
	run_housekeeping();
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;

	for (size_t i = 0; i < ARRAY_SIZE(ctrls); i++) {
		t_pred = radiant_channel_next_slot(CH);
		missed = s->slots_missed;

		t = air_clean_tt(dev, 0x0Bu, ctrls[i], 5u);
		t_next = radiant_channel_next_slot(CH);

		zassert_not_equal(t + PERIOD_US, t_next,
				  "ctrl 0x%02x re-anchored the slot clock",
				  ctrls[i]);
		zassert_equal(0u, (uint32_t)((t_next - t_pred) % PERIOD_US),
			      "ctrl 0x%02x moved the slot phase", ctrls[i]);
		zassert_equal(missed, s->slots_missed,
			      "ctrl 0x%02x: the window was not counted heard",
			      ctrls[i]);
		zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));
	}
	zassert_equal(0u, count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL),
		      "a window that heard a reply or an ACK raised RX_FAIL");

	/* Control: the master's broadcast re-anchors. */
	t = air_clean_tt(dev, 0x0Bu, RADIANT_CTRL_BROADCAST, 5u);
	zassert_equal(t + PERIOD_US, radiant_channel_next_slot(CH),
		      "control: the broadcast did not re-anchor");

	end_of_test();
}

/*
 * A wildcard search that hears an ACK first must not acquire on it: it would
 * land 2.19 ms off the master's grid, and the ACK's echoed payload would reach
 * the host as BROADCAST_DATA. The master's broadcast later in the same window
 * is what it acquires on.
 */
ZTEST(api, test_a_search_does_not_acquire_on_an_ack)
{
	const struct fake_radio_arm *w;
	uint8_t        frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t        len;
	uint16_t       number;
	radiant_time_t t_ack;
	radiant_time_t t_bc;

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_lib_config_set((uint8_t)RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
				(uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_open(CH));

	w = armed_search_window();
	number = (uint16_t)(0x0500u | (w->filters[0].wild_last ? 0u
								: w->filters[0].addr[2]));
	zassert_true(w->t_close - w->t_open > 10000u,
		     "setup: the search window is too short for two frames");
	t_ack = w->t_open + 1000u;
	t_bc = w->t_open + ((w->t_close - w->t_open) / 2u);

	len = fake_radio_build_ant_frame(frame, number, 0x0Bu, 5u, peer_payload);
	frame[6] = RADIANT_CTRL_ACK_LAST_SEQ0;
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_air_frame(t_ack, frame, len));
	frame[6] = RADIANT_CTRL_BROADCAST;
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_air_frame(t_bc, frame, len));

	/* The ACK alone: still searching, nothing posted. */
	fake_radio_advance_to(t_ack + 2000u);
	drain();
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH),
		      "the search acquired on an ACK");
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "the ACK reached the host as a broadcast");

	/* Then the broadcast: acquired, on the master's grid. */
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "the broadcast after the ACK did not acquire");
	zassert_equal(t_bc + PERIOD_US, radiant_channel_next_slot(CH),
		      "acquired off the master's grid");
	zassert_equal(1u, count_bcast_from(number));

	end_of_test();
}

/* ---------------------------------------------------------------------------
 * The acquiring frame keeps its message kind (A3)
 *
 * The search acquires on any master's slot opener: a broadcast (0x0A), a
 * burst's packet 0 (0x8A) or acknowledged data (0xAA). Until 2026-11-25 all
 * three went to the host as BROADCAST_DATA, and nothing acknowledged the
 * exchange, so its sender counted it failed and resent it.
 * ---------------------------------------------------------------------------
 */

/* Device 0x05xx on `ctrl` in the armed search window, 1 ms in. The low byte
 * is the window's first filter's (any, on a wild_last window). Returns its
 * t_sync; nothing is advanced. */
static radiant_time_t air_acquiring(uint8_t ctrl, uint16_t *dev)
{
	const struct fake_radio_arm *w = armed_search_window();
	uint8_t                      frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t                      len;
	radiant_time_t               t = w->t_open + 1000u;

	*dev = (uint16_t)(0x0500u | (w->filters[0].wild_last
					     ? 0u
					     : w->filters[0].addr[2]));
	len = fake_radio_build_ant_frame(frame, *dev, 0x0Bu, 5u, peer_payload);
	frame[6] = ctrl;
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_air_frame(t, frame, len),
		      "could not put device %u on the air", (unsigned int)*dev);
	return t;
}

/* Host messages `id` on CH carrying device `dev` in their extended tail
 * (count_bcast_from() for any message kind). */
static uint32_t count_msgs_from(uint8_t id, uint16_t dev)
{
	uint32_t n = 0u;

	for (uint32_t i = 0u; i < n_msg && i < MSGLOG_MAX; i++) {
		const struct msg_rec *m = &msglog[i];

		if (m->id != id || m->len < (EXT_DTYPE + 1u) ||
		    (m->data[EXT_FLAG] & (uint8_t)RADIANT_WIRE_EXT_FLAG_CHANNEL_ID) == 0u) {
			continue;
		}
		if ((uint16_t)((uint16_t)m->data[EXT_NUM_LO] |
			       ((uint16_t)m->data[EXT_NUM_HI] << 8)) == dev) {
			n++;
		}
	}
	return n;
}

/* The n-th (from 0) BURST_DATA in the log, or NULL. */
static const struct msg_rec *nth_burst(uint32_t nth)
{
	for (uint32_t i = 0u; i < n_msg && i < MSGLOG_MAX; i++) {
		if (msglog[i].id != (uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID) {
			continue;
		}
		if (nth-- == 0u) {
			return &msglog[i];
		}
	}
	return NULL;
}

static uint8_t burst_seq_of(const struct msg_rec *m)
{
	return (uint8_t)((m->data[0] >> RADIANT_WIRE_BURST_HEADER_SEQ_SHIFT) &
			 RADIANT_WIRE_BURST_HEADER_SEQ_MASK);
}

static bool burst_last_of(const struct msg_rec *m)
{
	return (m->data[0] & RADIANT_WIRE_BURST_HEADER_LAST) != 0u;
}

/* Bidirectional: delivered once as ACKNOWLEDGED_DATA, never as a broadcast,
 * and acknowledged on the slot-reply turnaround (0xF2 at +2190). */
ZTEST(api, test_acquiring_on_acknowledged_data_delivers_and_acks_it)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	const uint8_t  reply = radiant_ctrl_reply_for(RADIANT_CTRL_ACK_DATA_OPEN);
	const struct fake_radio_arm *ack;
	uint16_t       dev;
	uint32_t       dropped;
	radiant_time_t t;

	open_wildcard_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE);
	dropped = s->acq_exchange_dropped;

	t = air_acquiring(RADIANT_CTRL_ACK_DATA_OPEN, &dev);
	fake_radio_advance_to(t + RADIANT_TRANSFER_OPENER_REPLY_US + 1000u);
	drain();

	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "acknowledged data did not acquire the channel");
	zassert_equal(1u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "the acquiring acknowledged data was not delivered once");
	zassert_equal(1u, count_msgs_from((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID,
					  dev),
		      "the acknowledged data went up without its sender");
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "the acquiring acknowledged data went up as a broadcast");
	ack = last_tx_with_ctrl(reply);
	zassert_not_null(ack, "the acquiring acknowledged data was not ACKed");
	zassert_equal(1u, count_tx_with_ctrl(reply));
	zassert_equal(t + RADIANT_TRANSFER_OPENER_REPLY_US, ack->t_sync_at,
		      "the ACK missed the opener's reply turnaround");
	zassert_equal(dropped, s->acq_exchange_dropped);
	zassert_equal(t + PERIOD_US, radiant_channel_next_slot(CH),
		      "the channel did not anchor on the opener");

	end_of_test();
}

/* SLAVE_RX_ONLY: delivered as ACKNOWLEDGED_DATA, and nothing transmitted. */
ZTEST(api, test_acquiring_on_acknowledged_data_rx_only_delivers_without_tx)
{
	uint16_t       dev;
	uint32_t       arms_tx;
	radiant_time_t t;

	open_wildcard_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY);
	arms_tx = fake_radio_stats()->arms_tx;

	t = air_acquiring(RADIANT_CTRL_ACK_DATA_OPEN, &dev);
	fake_radio_advance_to(t + RADIANT_TRANSFER_OPENER_REPLY_US + 1000u);
	drain();

	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));
	zassert_equal(1u, count_msgs_from((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID,
					  dev),
		      "the acquiring acknowledged data was not delivered once");
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "the acquiring acknowledged data went up as a broadcast");
	zassert_equal(arms_tx, fake_radio_stats()->arms_tx,
		      "a receive-only channel transmitted");

	end_of_test();
}

/* A burst's packet 0 (0x8A) acquires and opens the burst: BURST_DATA
 * sequence 0 with its sender, ACKed at +2190, and the continuation, aired
 * RADIANT_TRANSFER_NEXT_PACKET_US after that ACK, arrives as sequence 1, LAST. */
ZTEST(api, test_acquiring_on_a_burst_opener_delivers_the_burst)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	const struct fake_radio_arm *ack;
	const struct msg_rec        *m;
	uint8_t        frame[AIR_LEN];
	uint8_t        ctrl1 = 0u;
	uint16_t       dev;
	uint32_t       dropped;
	radiant_time_t t;
	radiant_time_t t1;

	open_wildcard_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE);
	dropped = s->acq_exchange_dropped;

	t = air_acquiring(RADIANT_CTRL_BURST_OPEN_SEQ0, &dev);
	zassert_ok(radiant_transfer_ctrl(1u, true, true, &ctrl1));
	t1 = t + RADIANT_TRANSFER_OPENER_REPLY_US + RADIANT_TRANSFER_NEXT_PACKET_US;
	(void)build_peer_frame_for(frame, dev, ctrl1, peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_air_frame(t1, frame, AIR_LEN));
	fake_radio_advance_to(t1 + RADIANT_TRANSFER_REPLY_US + 3000u);
	drain();

	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "the burst's packet 0 went up as a broadcast");
	ack = last_tx_with_ctrl(radiant_ctrl_reply_for(RADIANT_CTRL_BURST_OPEN_SEQ0));
	zassert_not_null(ack, "packet 0 was not ACKed");
	zassert_equal(t + RADIANT_TRANSFER_OPENER_REPLY_US, ack->t_sync_at);
	zassert_equal(1u, count_msgs_from((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID, dev),
		      "packet 0 went up without its sender");
	m = nth_burst(0u);
	zassert_not_null(m, "packet 0 was not delivered");
	zassert_equal(0u, burst_seq_of(m));
	zassert_false(burst_last_of(m));
	m = nth_burst(1u);
	zassert_not_null(m, "the continuation was not delivered");
	zassert_equal(1u, burst_seq_of(m));
	zassert_true(burst_last_of(m));
	zassert_not_null(last_tx_with_ctrl(radiant_ctrl_reply_for(ctrl1)),
			 "the continuation was not ACKed");
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_RX_FAILED));
	zassert_equal(dropped, s->acq_exchange_dropped);

	end_of_test();
}

/* The burst opened by the acquiring 0x8A, then abandoned by its sender:
 * packet 0 as BURST_DATA sequence 0, then exactly one TRANSFER_RX_FAILED. */
ZTEST(api, test_acquiring_on_a_burst_opener_then_abandoned_raises_rx_failed)
{
	const struct msg_rec *m;
	uint16_t       dev;
	radiant_time_t t;

	open_wildcard_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE);

	t = air_acquiring(RADIANT_CTRL_BURST_OPEN_SEQ0, &dev);
	/* Twenty repeated acknowledgements, ~66 ms, then the burst is over. */
	fake_radio_advance_to(t + 100000u);
	drain();

	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));
	zassert_equal(1u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID));
	m = nth_burst(0u);
	zassert_not_null(m);
	zassert_equal(0u, burst_seq_of(m));
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID));
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_RX_FAILED),
		      "an abandoned burst must raise RX_FAILED exactly once");

	end_of_test();
}

#if defined(CONFIG_RADIANT_SEARCH_PAST_UNANSWERED)
/* A frame of the device air_acquiring() put on the air, at `t`. */
static void air_same_device(uint16_t dev, uint8_t ctrl, radiant_time_t t)
{
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len = fake_radio_build_ant_frame(frame, dev, 0x0Bu, 5u, peer_payload);

	frame[6] = ctrl;
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_air_frame(t, frame, len));
}

/* CONFIG_RADIANT_SEARCH_PAST_UNANSWERED: a burst's packet 0 and its repeat
 * 3.74 ms on, both heard too late to acknowledge, leave the channel searching
 * and the host untold; the broadcast after them is what it acquires on, on
 * the master's grid. */
ZTEST(api, test_a_search_goes_on_past_a_burst_it_cannot_answer)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	const struct fake_radio_arm    *w;
	uint16_t       dev;
	uint32_t       passed;
	uint32_t       dropped;
	uint32_t       arms_tx;
	radiant_time_t t;
	radiant_time_t t_bc;

	open_wildcard_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE);
	passed = s->acq_exchange_passed;
	dropped = s->acq_exchange_dropped;
	arms_tx = fake_radio_stats()->arms_tx;
	w = armed_search_window();

	fake_radio_set_rx_frame_delay_us(RADIANT_TRANSFER_OPENER_REPLY_US + 1000u);
	t = air_acquiring(RADIANT_CTRL_BURST_OPEN_SEQ0, &dev);
	air_same_device(dev, RADIANT_CTRL_BURST_OPEN_SEQ0,
			t + RADIANT_TRANSFER_OPENER_REPLY_US +
				RADIANT_TRANSFER_NEXT_PACKET_US);
	t_bc = t + 20000u;
	zassert_true(t_bc + 5000u < w->t_close, "setup: the window is too short");
	air_same_device(dev, RADIANT_CTRL_BROADCAST, t_bc);

	fake_radio_advance_to(t_bc - 1000u);
	drain();
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH),
		      "the search ended on a burst nobody was told of");
	zassert_equal(passed + 2u, s->acq_exchange_passed);
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID));
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID));

	fake_radio_advance_to(t_bc + RADIANT_TRANSFER_OPENER_REPLY_US + 3000u);
	drain();
	fake_radio_restore_delays();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "the broadcast did not end the search");
	zassert_equal(t_bc + PERIOD_US, radiant_channel_next_slot(CH),
		      "acquired off the master's grid");
	zassert_equal(1u, count_bcast_from(dev));
	zassert_equal(dropped, s->acq_exchange_dropped);
	zassert_equal(arms_tx, fake_radio_stats()->arms_tx, "something was transmitted");

	end_of_test();
}

/* A master that sends nothing but exchanges is not searched for without end:
 * the first one 1 s after the first passed over is taken, and dropped, as
 * without the option. The next search has its whole second again. */
ZTEST(api, test_a_search_passes_unanswered_exchanges_for_a_second_at_most)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	uint16_t       dev;
	uint32_t       passed;
	uint32_t       dropped;
	uint32_t       heard = 0u;
	radiant_time_t t;
	radiant_time_t first = 0u;

	open_wildcard_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE);
	passed = s->acq_exchange_passed;
	dropped = s->acq_exchange_dropped;
	fake_radio_set_rx_frame_delay_us(RADIANT_TRANSFER_OPENER_REPLY_US + 1000u);
	do {
		const struct fake_radio_arm *w = armed_search_window();

		t = air_acquiring(RADIANT_CTRL_ACK_DATA_OPEN, &dev);
		first = (heard == 0u) ? t : first;
		heard++;
		fake_radio_advance_to(t + RADIANT_TRANSFER_OPENER_REPLY_US + 3000u);
		drain();
		zassert_equal(t - first >= 1000000u,
			      radiant_channel_state_get(CH) == RADIANT_CH_STATE_TRACKING,
			      "%u us after the first", (uint32_t)(t - first));
		if (radiant_channel_state_get(CH) == RADIANT_CH_STATE_SEARCHING) {
			/* the next chunk; the pump posts it if the set is done */
			fake_radio_advance_past_close(w->t_close);
			drain();
			radiant_ant_test_kick();
			k_sleep(K_MSEC(1));
		}
		zassert_true(heard < 100u, "never taken");
	} while (radiant_channel_state_get(CH) == RADIANT_CH_STATE_SEARCHING);
	fake_radio_restore_delays();

	zassert_true(heard > 2u, "setup: only %u heard", heard);
	zassert_equal(passed + heard - 1u, s->acq_exchange_passed);
	zassert_equal(dropped + 1u, s->acq_exchange_dropped);
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID));

	end_of_test();
}

/* A receive-only channel owes no acknowledgement, so late is not too late. */
ZTEST(api, test_a_receive_only_search_ends_on_a_late_exchange)
{
	uint16_t       dev;
	radiant_time_t t;

	open_wildcard_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY);
	fake_radio_set_rx_frame_delay_us(RADIANT_TRANSFER_OPENER_REPLY_US + 1000u);
	t = air_acquiring(RADIANT_CTRL_ACK_DATA_OPEN, &dev);
	fake_radio_advance_to(t + RADIANT_TRANSFER_OPENER_REPLY_US + 3000u);
	drain();
	fake_radio_restore_delays();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));
	zassert_equal(1u, count_msgs_from((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID,
					  dev));

	end_of_test();
}
#else
/* The callback runs past the arm lead (an MPSL search frame can reach it
 * ~23 ms late): the ACK slot cannot be reached, so the channel acquires and
 * the message is dropped, unacknowledged and undelivered, and counted. */
ZTEST(api, test_acquiring_on_acknowledged_data_too_late_to_ack_drops_it)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	uint16_t       dev;
	uint32_t       dropped;
	uint32_t       arms_tx;
	radiant_time_t t;

	open_wildcard_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE);
	dropped = s->acq_exchange_dropped;
	arms_tx = fake_radio_stats()->arms_tx;

	fake_radio_set_rx_frame_delay_us(RADIANT_TRANSFER_OPENER_REPLY_US + 1000u);
	t = air_acquiring(RADIANT_CTRL_ACK_DATA_OPEN, &dev);
	fake_radio_advance_to(t + RADIANT_TRANSFER_OPENER_REPLY_US + 3000u);
	drain();
	fake_radio_restore_delays();

	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "a late acquiring frame must still acquire");
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "an exchange that could not be ACKed was delivered");
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "the exchange went up as a broadcast");
	zassert_equal(arms_tx, fake_radio_stats()->arms_tx,
		      "something was transmitted for an unreachable ACK slot");
	zassert_equal(dropped + 1u, s->acq_exchange_dropped,
		      "the dropped exchange was not counted");

	end_of_test();
}
#endif

/* A background scan reports each frame as its kind (Rev 5.1 section 9.5.4.5;
 * api_scan_msg()). One frame of `ctrl` in the scan's window; returns how many
 * data messages it produced and the last one in *out. */
static uint32_t scan_hears(uint8_t ctrl, const struct msg_rec **out)
{
	const struct fake_radio_arm *w;
	uint8_t  frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t  len;
	uint16_t dev;
	uint32_t n = 0u;

	open_background_scan_channel();
	clear_msglog();
	w = armed_search_window();
	dev = (uint16_t)(0x0500u | (w->filters[0].wild_last ? 0x37u
							    : w->filters[0].addr[2]));
	len = fake_radio_build_ant_frame(frame, dev, 0x0Bu, 5u, peer_payload);
	frame[6] = ctrl;
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(w->t_open + 1000u, frame, len));
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH));

	*out = NULL;
	for (uint32_t i = 0u; i < n_msg && i < MSGLOG_MAX; i++) {
		uint8_t id = msglog[i].id;

		if (id == (uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID ||
		    id == (uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID ||
		    id == (uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID) {
			n++;
			*out = &msglog[i];
		}
	}
	return n;
}

ZTEST(api, test_a_scan_reports_a_broadcast_as_broadcast_data)
{
	const struct msg_rec *m;

	zassert_equal(1u, scan_hears(RADIANT_CTRL_BROADCAST, &m));
	zassert_equal((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID, m->id);
	end_of_test();
}

ZTEST(api, test_a_scan_reports_acknowledged_data_as_acknowledged_data)
{
	const struct msg_rec *m;

	zassert_equal(1u, scan_hears(RADIANT_CTRL_ACK_DATA_OPEN, &m));
	zassert_equal((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID, m->id,
		      "0xAA reached the host as message 0x%02x", m->id);
	zassert_true(m->len > 9u, "acknowledged data lost its extended data");
	end_of_test();
}

ZTEST(api, test_a_scan_reports_a_burst_opener_as_burst_packet_0)
{
	const struct msg_rec *m;

	zassert_equal(1u, scan_hears(RADIANT_CTRL_BURST_OPEN_SEQ0, &m));
	zassert_equal((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID, m->id,
		      "0x8A reached the host as message 0x%02x", m->id);
	zassert_equal(0u, burst_seq_of(m));
	zassert_false(burst_last_of(m));
	zassert_true(m->len > 9u, "burst packet 0 lost its extended data");
	end_of_test();
}

/* In-slot burst packets: sequence 1 for the on-air sequence bit set, 2 for
 * it clear, LAST from bit 5; no extended data on a continuation (7.1.1). */
ZTEST(api, test_a_scan_reports_an_in_slot_burst_packet_with_its_sequence)
{
	static const struct {
		uint8_t ctrl;
		uint8_t seq;
		bool    last;
	} k[] = {
		{ RADIANT_CTRL_BURST_SEQ1, 1u, false },
		{ RADIANT_CTRL_BURST_SEQ0, 2u, false },
		{ RADIANT_CTRL_BURST_LAST_SEQ1, 1u, true },
		{ RADIANT_CTRL_BURST_LAST_SEQ0, 2u, true },
	};

	for (size_t i = 0; i < ARRAY_SIZE(k); i++) {
		const struct msg_rec *m;

		api_reset(false);
		zassert_equal(1u, scan_hears(k[i].ctrl, &m), "ctrl 0x%02x",
			      k[i].ctrl);
		zassert_equal((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID, m->id,
			      "ctrl 0x%02x reached the host as message 0x%02x",
			      k[i].ctrl, m->id);
		zassert_equal(k[i].seq, burst_seq_of(m), "ctrl 0x%02x", k[i].ctrl);
		zassert_equal(k[i].last, burst_last_of(m), "ctrl 0x%02x",
			      k[i].ctrl);
		zassert_equal(9u, m->len, "ctrl 0x%02x: a continuation carried "
			      "extended data", k[i].ctrl);
		end_of_test();
	}
}

/* An ACK carries the acknowledger's buffer, not a message, and an unknown
 * control byte is no message: neither is posted; both are counted. */
ZTEST(api, test_a_scan_does_not_report_an_ack_or_an_unknown_frame)
{
	static const uint8_t ctrls[] = {
		RADIANT_CTRL_ACK_LAST_SEQ0, /* 0xE2 */
		RADIANT_CTRL_ACK_SEQ1,      /* 0xD2 */
		0x2Au,                      /* unknown */
	};
	const struct radiant_api_stats *s = radiant_api_stats_get();

	for (size_t i = 0; i < ARRAY_SIZE(ctrls); i++) {
		const struct msg_rec *m;
		uint32_t              unposted;

		api_reset(false);
		unposted = s->scan_unposted;
		zassert_equal(0u, scan_hears(ctrls[i], &m),
			      "ctrl 0x%02x reached the host", ctrls[i]);
		zassert_equal(unposted + 1u, s->scan_unposted,
			      "ctrl 0x%02x was not counted", ctrls[i]);
		end_of_test();
	}
}

/*
 * Kill the window the channel currently has pending and return with its
 * DONE_MISSED already delivered. Every arm is refused while the window is
 * posted, so it is never offered to the air at all - which is the shape that
 * matters here, a window reported MISSED having never been armed. On hardware
 * the same shape comes from arm_next() having committed the radio up to a
 * quarter of a second out (want_preempt()'s unopened-bounded-RX branch, covered
 * by radiant/tests/src/test_sched.c); a refused arm reaches the same terminal
 * without needing a second channel to produce the contention.
 *
 * Nothing is armed while the clock is moved, so no callback fires and the pass
 * that reports the miss is the explicit tick below - not a housekeeping pump,
 * which is the entire point of the assertions in the callers.
 */
static void api_kill_the_pending_window(void)
{
	zassert_true(radiant_sched_pending(CH),
		     "no window was pending to kill - the channel had already "
		     "stopped asking for them, which is the very defect this "
		     "helper is used to test");
	zassert_true(fake_radio_is_idle(), "the window was armed after all: %s",
		     fake_radio_busy_reason());

	/* Past the pending window's close but short of the one after it, so
	 * exactly one slot dies. */
	fake_radio_advance((uint64_t)PERIOD_US + 20000u);

	/* Arms work again from here, so what the callers assert is the POST and
	 * not a second refusal leaving the old request in place. */
	fake_radio_force_arm_repeat(RADIANT_RADIO_OK_RC, 0u);
	zassert_equal(RADIANT_RADIO_OK_RC, radiant_sched_tick());
}

/*
 * A TRACKED WINDOW THAT NEVER ARMED OWES ITS SUCCESSOR IMMEDIATELY.
 *
 * api_sched_armed() sets track_repost, so a window that ran and heard nothing
 * re-posts from its own terminal. A window reported MISSED never reached
 * api_sched_armed(), so before this fix the terminal advanced the slot clock
 * and posted nothing: the channel then waited up to RADIANT_API_HOUSEKEEP_MS
 * (50 ms) for the pump, by which time arm_next() has committed the radio to
 * something far away and the window that clock advance just computed is missed
 * in its turn. Eight of those in a row is RX_FAIL_GO_TO_SEARCH - a ~2 s dropout
 * produced entirely by scheduling, with nothing wrong on the air.
 *
 * The discriminating assertion is `pending` with NO SLEEP AT ALL. Contrast
 * test_a_wedged_reply_is_recovered_by_housekeeping above, which sleeps
 * 3 x RADIANT_API_HOUSEKEEP_MS on purpose because the pump is its subject:
 * here a sleep would hide the defect completely, since the pump does recover
 * eventually and this is a test about when. The pump counter is asserted
 * unchanged so that "no sleep" is a fact about what ran rather than about how
 * this test happens to be written.
 */
ZTEST(api, test_a_missed_tracked_window_reposts_with_no_pump_at_all)
{
	const struct fake_radio_arm *tw;
	uint16_t                     dev_a;
	uint32_t                     pumps_before;
	uint32_t                     missed_before;

	api_long_match();

	open_and_acquire_slave(&dev_a);

	/* The FIRST tracked window legitimately comes from the pump - nothing
	 * has completed yet. Its successor is the subject. */
	run_housekeeping();
	tw = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(tw, "setup: no tracked window was armed after acquiring");
	zassert_false(tw->terminated, "setup: the tracked window had already ended");

	/* Run it out with every subsequent arm refused, so the window its
	 * completion re-posts stays in the scheduler's slot and never gets
	 * armed. RADIANT_RADIO_EBUSY leaves a request pending, which is what
	 * makes it the right refusal to use: the slot is occupied by a window
	 * that will die where it stands. */
	fake_radio_force_arm_repeat(RADIANT_RADIO_EBUSY, 64u);
	fake_radio_advance_past_close(tw->t_close);
	drain();

	pumps_before = radiant_api_stats_get()->pumps;
	missed_before = radiant_api_stats_get()->sched_missed;

	api_kill_the_pending_window();

	zassert_equal(missed_before + 1u, radiant_api_stats_get()->sched_missed,
		      "the window did not die as a scheduling miss, so this "
		      "test exercised nothing");
	zassert_true(radiant_sched_pending(CH),
		     "a tracked window was reported MISSED and the channel "
		     "posted nothing to replace it. It is now waiting for the "
		     "50 ms housekeeping pump, by which time the radio is "
		     "committed elsewhere and the next window is missed too");
	zassert_equal(pumps_before, radiant_api_stats_get()->pumps,
		      "a housekeeping pump ran during the test, so the re-post "
		      "asserted above may have come from the pump rather than "
		      "from the terminal");
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "one missed window dropped the channel out of tracking");

	end_of_test();
}

/*
 * AND THE DROPOUT IT CAUSED IS GONE. RADIANT_CHANNEL_RX_FAIL_TO_SEARCH is
 * eight CONSECUTIVE misses, so the ~2 s dropout was never one bad window - it
 * was a window dying, its successor being posted too late to be armed, and that
 * repeating. Nine scheduling misses are forced here, each with the sensor
 * audibly present in the window either side of it, and the channel must stay
 * tracking throughout: with the successor posted from the terminal it is armed
 * in time, hears the sensor, and the miss run resets at one every time.
 *
 * Nine, not eight, so the run is past the threshold rather than at it.
 *
 * What this does NOT prove, said plainly: the mock's arms are refused
 * synchronously, so the contention that produced the original run is modelled
 * by the refusal rather than reproduced. The scheduler-side half - a bounded
 * receive re-posted behind a radio already committed - is pinned in
 * radiant/tests/src/test_sched.c
 * (test_an_unopened_window_gives_way_to_a_receive_that_starts_earlier).
 */
ZTEST(api, test_nine_scheduling_misses_never_reach_rx_fail_go_to_search)
{
	uint16_t dev_a;
	uint32_t pumps_before;
	uint32_t missed_before;
	uint32_t i;

	api_long_match();

	open_and_acquire_slave(&dev_a);
	run_housekeeping();

	pumps_before = radiant_api_stats_get()->pumps;
	missed_before = radiant_api_stats_get()->sched_missed;

	for (i = 0u; i < 9u; i++) {
		const struct fake_radio_arm *tw = last_arm_of(FAKE_RADIO_ARM_RX);

		zassert_not_null(tw, "round %u: no tracked window was armed", i);
		zassert_false(tw->terminated,
			      "round %u: the tracked window had already ended", i);

		/* The sensor is there, in this window. A miss run only resets on
		 * a slot that was actually heard, so this is what separates
		 * "scheduling dropped a window" from "the sensor went away". */
		air_tracked_frame(tw, dev_a);

		/* The successor this window's completion posts is refused once,
		 * so it is the one that dies unarmed. */
		fake_radio_force_next_arm(RADIANT_RADIO_EBUSY);
		fake_radio_advance_past_close(tw->t_close);
		drain();

		api_kill_the_pending_window();
		drain();

		zassert_true(radiant_sched_pending(CH),
			     "round %u: the channel stopped asking for windows "
			     "after a miss", i);
		zassert_equal(RADIANT_CH_STATE_TRACKING,
			      radiant_channel_state_get(CH),
			      "round %u: the channel left TRACKING", i);
	}

	zassert_true(radiant_api_stats_get()->sched_missed >= missed_before + 9u,
		     "only %u scheduling misses were forced; the run never "
		     "reached RX_FAIL_TO_SEARCH's threshold and this test "
		     "proved nothing",
		     radiant_api_stats_get()->sched_missed - missed_before);
	zassert_equal(pumps_before, radiant_api_stats_get()->pumps,
		      "a housekeeping pump ran, so recovery cannot be "
		      "attributed to the terminal's re-post");
	zassert_equal(0u,
		      count_channel_events(CH,
					   (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH),
		      "nine scheduling misses dropped a live channel back to "
		      "searching - the ~2 s dropout is back");
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));
	zassert_true(count_bcast_from(dev_a) >= 8u,
		     "only %u frames from the sensor reached the host across "
		     "nine rounds; the windows either side of each miss were "
		     "not being served, so the miss run was never really reset",
		     count_bcast_from(dev_a));

	end_of_test();
}

/*
 * AND THE TRANSMIT SIDE OWED ITSELF EXACTLY THE SAME THING.
 *
 * The two tests above are the receive half. A master's slot that never went out
 * reaches the same terminal by the same route - pass_step() clears the slot and
 * reports DONE_MISSED (radiant_sched.c's `expired` branch), so after the clock
 * advance the channel holds NO scheduler request at all - and until this fix
 * nothing re-posted one. The next transmit came from api_housekeep(), i.e. up to
 * RADIANT_API_HOUSEKEEP_MS (50 ms) later: a fifth of an ANT+ period of pure
 * scheduling latency bolted onto a slot that was already lost, on the leg this
 * dongle exists to keep sub-millisecond. Worse, once the pump is late enough
 * that arm_next() has committed the radio elsewhere, the slot the clock advance
 * computed is missed in its turn, and a master can stutter for as long as the
 * contention lasts.
 *
 * WHY THIS FAILS WITHOUT THE FIX, precisely: `slot_clear()` runs before
 * `notify_done()` on that path, so at the instant api_sched_done() is entered
 * the channel has no pending request. The ONLY thing that can make
 * radiant_sched_pending(CH) true again before a pump is a post from inside that
 * same callback. The pump counter is asserted unchanged, so "no pump" is a fact
 * about what ran rather than about how the test is written - the same
 * discriminator test_a_missed_tracked_window_reposts_with_no_pump_at_all uses,
 * and the reason neither test sleeps.
 *
 * api_kill_the_pending_window() is shared with the tracked twin on purpose: it
 * knows nothing about slot kind, so the two tests differ only in the channel
 * type, which is what makes them a matched pair rather than two stories.
 */
ZTEST(api, test_a_missed_master_slot_reposts_with_no_pump_at_all)
{
	radiant_time_t t_tx;
	uint32_t       pumps_before;
	uint32_t       missed_before;
	radiant_time_t due_before;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);

	/* One good slot, so the master is anchored and its clock is a real
	 * measurement rather than an opening guess. */
	host_writes_broadcast();
	t_tx = run_one_master_slot();

	/* Every arm from here is refused, so the slot posted next - from the
	 * turnaround's close - sits in the scheduler and is never offered to
	 * the air: a MASTER_TX reported MISSED having never been armed - the
	 * shape hardware produces when arm_next() has already committed the
	 * radio elsewhere. RADIANT_RADIO_EBUSY is the right refusal because
	 * pass_step() returns STEP_DONE on it WITHOUT clearing the slot, so the
	 * request is still there to die where it stands. */
	fake_radio_force_arm_repeat(RADIANT_RADIO_EBUSY, 64u);

	/* Let the turnaround close; its completion posts the master's next
	 * transmit. */
	fake_radio_advance_past_close(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
			      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
	drain();

	zassert_true(radiant_sched_pending(CH),
		     "setup: the master's next slot was never posted, so "
		     "there was nothing for this test to miss");
	due_before = radiant_channel_next_slot(CH);
	zassert_not_equal(RADIANT_TIME_NEVER, due_before,
			  "setup: the master was already off the air");

	pumps_before = radiant_api_stats_get()->pumps;
	missed_before = radiant_api_stats_get()->slots_missed;
	drain();
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;

	api_kill_the_pending_window();
	drain();

	zassert_equal(missed_before + 1u, radiant_api_stats_get()->slots_missed,
		      "the master's slot did not die as a missed slot, so this "
		      "test exercised nothing");
	/* ADR 0024: a slot our own scheduling skipped is reported as
	 * EVENT_CHANNEL_COLLISION, once, and is not an EVENT_TX. */
	zassert_equal(1u,
		      count_channel_events(CH,
					   (uint8_t)RADIANT_WIRE_EVENT_CHANNEL_COLLISION),
		      "a master slot our scheduling skipped was not reported "
		      "as exactly one EVENT_CHANNEL_COLLISION");
	zassert_equal(0u, count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_TX),
		      "a master slot that never went out was reported as "
		      "EVENT_TX");
	zassert_true(radiant_sched_pending(CH),
		     "a master's transmit slot was reported MISSED and the "
		     "channel posted nothing to replace it. The next broadcast "
		     "now waits on the 50 ms housekeeping pump - a fifth of a "
		     "period of scheduling latency on the transmit leg, and "
		     "long enough for the radio to be committed elsewhere by "
		     "the time it arrives");
	zassert_equal(pumps_before, radiant_api_stats_get()->pumps,
		      "a housekeeping pump ran during the test, so the re-post "
		      "asserted above may have come from the pump rather than "
		      "from the terminal");

	/* Boundedness, asserted rather than argued: the re-posted slot is
	 * strictly later than the one that died, so it cannot produce another
	 * immediate terminal and the sequence advances in time. */
	zassert_true(radiant_channel_next_slot(CH) > due_before,
		     "the re-posted slot is not later than the one it replaces "
		     "- the terminal could re-post the same dead instant "
		     "forever");

	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "one missed slot dropped the master out of tracking");

	end_of_test();
}

/*
 * The host's event filter covers the master's collision too: bit 8 filters
 * code 9 (bit N filters code N + 1). The miss is still counted.
 */
ZTEST(api, test_a_filtered_master_collision_never_reaches_the_host)
{
	radiant_time_t t_tx;
	uint32_t       missed_before;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	host_writes_broadcast();
	t_tx = run_one_master_slot();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_event_filtering_set(0x0100u));
	/* Refused from before the close, so the next slot stays unarmed
	 * whether the callback or the pump posts it. */
	fake_radio_force_arm_repeat(RADIANT_RADIO_EBUSY, 64u);
	fake_radio_advance_past_close(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
				      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
	drain();
	if (!radiant_sched_pending(CH)) {
		run_housekeeping();
	}
	zassert_true(radiant_sched_pending(CH),
		     "setup: the master's next slot was never posted");

	missed_before = radiant_api_stats_get()->slots_missed;
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;

	api_kill_the_pending_window();
	drain();

	zassert_equal(missed_before + 1u, radiant_api_stats_get()->slots_missed,
		      "setup: no master slot was missed");
	zassert_equal(0u,
		      count_channel_events(CH,
					   (uint8_t)RADIANT_WIRE_EVENT_CHANNEL_COLLISION),
		      "the host received EVENT_CHANNEL_COLLISION with it "
		      "filtered");

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_event_filtering_set(0u));
	end_of_test();
}

/*
 * A LISTENING MASTER POSTS ITS NEXT SLOT FROM THE TURNAROUND'S CLOSE.
 *
 * The completion interrupt that closes the turnaround runs the scheduler's
 * pass straight after api_sched_done(). If the master's next transmit is not
 * pending by then, the pass may commit the radio to another channel's
 * transmit up to a period away, and the master's slot, posted later by the
 * event thread's pump, expires behind it (12-06 comparison: an 8 Hz master
 * beside three 4 Hz ones sent 87 % of its slots). Slaves already re-post
 * from the callback (track_repost); this pins the master's equivalent. No
 * pump runs, and the counter proves it.
 */
ZTEST(api, test_a_listening_masters_next_slot_is_posted_from_the_turnaround_close)
{
	radiant_time_t t_tx;
	uint32_t       pumps_before;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	(void)run_one_quiet_period();
	host_writes_broadcast();

	pumps_before = radiant_api_stats_get()->pumps;
	t_tx = run_one_master_slot();
	fake_radio_advance_past_close(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
				      RADIANT_TRANSFER_ACK_GUARD_US + 9u);

	zassert_equal(pumps_before, radiant_api_stats_get()->pumps,
		      "a pump ran, so the assertion below says nothing about "
		      "the callback");
	zassert_true(radiant_sched_pending(CH),
		     "the turnaround closed and the master's next slot was not "
		     "posted: it now waits for the event thread, after the "
		     "pass that may commit the radio elsewhere");
	zassert_true(radiant_channel_next_slot(CH) > t_tx,
		     "the posted slot is not later than the one that went out");

	end_of_test();
}

/*
 * Payload freshness is unchanged: a host write made between the transmit and
 * the turnaround's close (what a host does on EVENT_TX, when the event
 * thread delivers it before the turnaround ends) goes out in the next slot.
 */
ZTEST(api, test_a_write_before_the_turnaround_closes_goes_out_next_slot)
{
	static const uint8_t fresh[8] = {
		0x52u, 0x01u, 0x02u, 0x03u, 0x04u, 0x05u, 0x06u, 0x07u
	};
	const struct fake_radio_arm *tx;
	radiant_time_t               t_tx;
	uint8_t                      buf[8];

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	(void)run_one_quiet_period();
	host_writes_broadcast();
	t_tx = run_one_master_slot();

	/* The turnaround is open: write now. */
	memcpy(buf, fresh, sizeof(buf));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_broadcast_message_tx(CH, 8u, buf));

	fake_radio_advance_past_close(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
				      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
	if (!radiant_sched_pending(CH)) {
		/* Without a post from the callback, the pump posts it. */
		run_housekeeping();
	}

	tx = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
	zassert_not_null(tx, "no next slot was armed");
	zassert_false(tx->terminated, "setup: the next slot already ran");
	zassert_true(tx->t_sync_at > t_tx, "setup: that is the old slot");
	zassert_mem_equal(fresh, &tx->body[BODY_D0], 8u,
			  "a write made before the turnaround closed did not "
			  "go out in the next slot");

	end_of_test();
}

/*
 * MASTER_TX_ONLY is not posted from the callback: its completion is the
 * transmit itself, before the event thread has delivered EVENT_TX, and a post
 * copies the payload, so posting there would send every write one period
 * late. The pump posts it, as before.
 */
ZTEST(api, test_a_master_tx_only_slot_is_not_posted_from_the_callback)
{
	uint32_t pumps_before;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER_TX_ONLY);
	host_writes_broadcast();
	(void)run_one_master_slot();
	host_writes_broadcast();

	pumps_before = radiant_api_stats_get()->pumps;
	(void)run_one_master_slot();
	fake_radio_advance(5000u);

	zassert_equal(pumps_before, radiant_api_stats_get()->pumps,
		      "a pump ran, so the assertion below proves nothing");
	zassert_false(radiant_sched_pending(CH),
		      "a MASTER_TX_ONLY channel's next slot was posted from "
		      "the callback, ahead of the host's write on EVENT_TX");

	run_housekeeping();
	zassert_true(radiant_sched_pending(CH),
		     "the pump did not post the MASTER_TX_ONLY channel's next "
		     "slot either");

	end_of_test();
}

/* A second master on channel 1, opened beside CH. */
static void open_master_on(uint8_t ch, uint16_t period, uint16_t devnum)
{
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(
			      ch, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(ch, devnum, DEVTYPE, TRANSTYPE));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(ch, period));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(ch, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_open(ch));
}

/*
 * TWO MASTERS: THE FASTER ONE SENDS EVERY SLOT.
 *
 * The 12-06 shape in miniature: a master at 4084 counts beside one at 8192.
 * The slow master's next transmit is pending most of the time and can be up
 * to 250 ms out; the fast one's is posted only after its turnaround. Posted
 * by the pump, it arrives after the turnaround's pass has armed the slow
 * transmit, sits behind it, and expires. Posted from the callback, the pass
 * sees it first and arms the earlier of the two.
 *
 * run_virtual_us() lets the event thread run (and pump) only between radio
 * events, after each callback's pass, which is where it runs on hardware.
 * The window is 48 fast periods: the fake radio logs 200 arms per case, and
 * each period of each listening master is two (transmit and turnaround).
 * The two channels open 60 ms apart so their slots never overlap in the
 * window (they drift by 24 counts per slow period).
 */
ZTEST(api, test_two_masters_the_faster_one_sends_every_slot)
{
	const uint16_t fast = 4084u;
	const uint16_t slow = 8192u;
	const uint32_t fast_us = (uint32_t)radiant_channel_counts_to_us(fast);
	const uint32_t n_fast = 48u;
	uint32_t       tx0;
	uint32_t       missed0;
	uint32_t       sent;

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	open_master_on(CH, fast, DEVNUM);
	run_virtual_us(60000u);
	open_master_on(CH + 1u, slow, (uint16_t)(DEVNUM + 1u));

	/* Two slow periods to settle, then the window. */
	run_virtual_us(2u * 2u * (uint64_t)fast_us);
	tx0 = ev_tx_n[CH];
	missed0 = radiant_api_stats_get()->slots_missed;

	run_virtual_us((uint64_t)n_fast * fast_us);
	sent = ev_tx_n[CH] - tx0;

	zassert_true(ev_tx_n[CH + 1u] > 0u, "setup: the slow master never sent");
	zassert_true(sent + 1u >= n_fast,
		     "the 4084-count master sent %u of its %u slots beside an "
		     "8192-count master; %u slots missed in the window",
		     sent, n_fast,
		     radiant_api_stats_get()->slots_missed - missed0);
	zassert_equal(missed0, radiant_api_stats_get()->slots_missed,
		      "%u master slots were missed in the window",
		      radiant_api_stats_get()->slots_missed - missed0);

	(void)radiant_ant_channel_close(CH + 1u);
	/* The run sent more events than the log holds; the counts above are
	 * what was asserted. */
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;
	end_of_test();
}

/*
 * MASTER_TX_ONLY does not listen, and that is the one master shape ANT
 * documents as not doing so. Bit 4 of the channel type is the master bit and
 * 0x50 is the exception; api_master_listens() is the only place in radiant_api.c
 * that asks the type rather than asking "is this a master", so this pins it.
 */
ZTEST(api, test_a_master_tx_only_channel_opens_no_turnaround)
{
	uint32_t rx_arms;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER_TX_ONLY);

	host_writes_broadcast();
	(void)run_one_master_slot();
	host_writes_broadcast();
	(void)run_one_master_slot();

	rx_arms = fake_radio_stats()->arms_rx;
	zassert_equal(0u, rx_arms,
		      "a MASTER_TX_ONLY channel armed %u receive windows",
		      rx_arms);

	end_of_test();
}

/*
 * The channel type's low nibble is dropped at assign (security review
 * 2026-11-22, Hardening). The status byte reports only bits 7:4, and some
 * paths masked the stored byte while others compared it raw, so 0x41 read
 * back as SLAVE_RX_ONLY and refused a broadcast yet acknowledged and took
 * acknowledged data and bursts, and 0x51 read back as MASTER_TX_ONLY yet
 * listened. Assign cannot refuse the byte (its permitted error set has no code
 * for a bad type), so the type is normalised there once and every reader
 * agrees.
 */
ZTEST(api, test_a_master_tx_only_type_with_low_bits_set_still_does_not_listen)
{
	uint8_t data[8] = { 0 };

	open_channel(0x51u);

	host_writes_broadcast();
	(void)run_one_master_slot();
	host_writes_broadcast();
	(void)run_one_master_slot();
	zassert_equal(0u, fake_radio_stats()->arms_rx,
		      "type 0x51 armed %u receive windows",
		      fake_radio_stats()->arms_rx);
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE,
		      radiant_ant_acknowledge_message_tx(CH, 8u, data),
		      "type 0x51 accepted acknowledged data it cannot hear acked");

	zassert_equal((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER_TX_ONLY,
		      radiant_channel_type_get(CH),
		      "the low nibble of the type byte was stored");

	end_of_test();
}

ZTEST(api, test_a_slave_rx_only_type_with_low_bits_set_never_transmits)
{
	uint8_t data[8] = { 0 };

	open_channel(0x41u);

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE,
		      radiant_ant_broadcast_message_tx(CH, 8u, data));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE,
		      radiant_ant_acknowledge_message_tx(CH, 8u, data),
		      "type 0x41 accepted acknowledged data");
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE,
		      radiant_ant_burst_tx(CH, 8u, data,
					   RADIANT_ANT_BURST_SEGMENT_START),
		      "type 0x41 accepted a burst");

	zassert_equal((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
		      radiant_channel_type_get(CH),
		      "the low nibble of the type byte was stored");

	end_of_test();
}

/* ---------------------------------------------------------------------------
 * Scheduler drops are collisions (owner decision 2026-11-15, ADR 0024)
 *
 * A tracked window the scheduler itself dropped - never armed, or expired
 * behind another channel's window - says nothing about the sensor. It is
 * reported as EVENT_CHANNEL_COLLISION (0x09), as Garmin's stick reports it,
 * and charged like a denial: the guard grows, the miss run does not.
 * ---------------------------------------------------------------------------
 */

ZTEST(api, test_a_scheduler_dropped_slot_is_a_collision_not_an_rx_fail)
{
	const struct fake_radio_arm *tw;
	uint16_t                     dev_a;
	uint32_t                     collided0;

	api_long_match();

	open_and_acquire_slave(&dev_a);
	run_housekeeping();
	tw = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(tw, "setup: no tracked window was armed");

	/* This window is heard, so the miss run is zero going in. Its
	 * successor is refused and dies unarmed. */
	air_tracked_frame(tw, dev_a);
	fake_radio_force_arm_repeat(RADIANT_RADIO_EBUSY, 64u);
	fake_radio_advance_past_close(tw->t_close);
	drain();

	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;
	collided0 = radiant_api_stats_get()->slots_collided;

	api_kill_the_pending_window();
	drain();

	zassert_equal(collided0 + 1u, radiant_api_stats_get()->slots_collided,
		      "the dropped window was not counted as a collision");
	zassert_equal(1u, count_channel_events(CH,
					       (uint8_t)RADIANT_WIRE_EVENT_CHANNEL_COLLISION),
		      "no EVENT_CHANNEL_COLLISION for a slot the scheduler dropped");
	zassert_equal(0u, count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL),
		      "a slot the scheduler dropped was reported as RX_FAIL, "
		      "which tells the host its sensor went quiet");
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));

	end_of_test();
}

ZTEST(api, test_scheduler_collisions_never_send_a_channel_to_search)
{
	const struct fake_radio_arm *tw;
	uint16_t                     dev_a;
	uint32_t                     collided0;
	uint32_t                     i;

	api_long_match();

	open_and_acquire_slave(&dev_a);
	run_housekeeping();
	tw = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(tw, "setup: no tracked window was armed");

	air_tracked_frame(tw, dev_a);
	fake_radio_force_arm_repeat(RADIANT_RADIO_EBUSY, 1000u);
	fake_radio_advance_past_close(tw->t_close);
	drain();

	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;
	collided0 = radiant_api_stats_get()->slots_collided;

	/* Ten periods, every window refused: past RX_FAIL_TO_SEARCH (8), short
	 * of the denial bound (RADIANT_CHANNEL_DENY_TO_SEARCH, 16), which
	 * collisions share because the guard is finite either way. */
	for (i = 0u; i < 10u; i++) {
		fake_radio_advance((uint64_t)PERIOD_US);
		zassert_equal(RADIANT_RADIO_OK_RC, radiant_sched_tick());
		drain();
	}

	zassert_true(radiant_api_stats_get()->slots_collided >= collided0 + 9u,
		     "only %u collisions; the test never passed eight",
		     radiant_api_stats_get()->slots_collided - collided0);
	zassert_equal(0u, count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL),
		      "scheduler collisions raised RX_FAIL");
	zassert_equal(0u,
		      count_channel_events(CH,
					   (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH),
		      "scheduler collisions sent a live channel to search");
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));

	fake_radio_force_arm_repeat(RADIANT_RADIO_OK_RC, 0u);
	end_of_test();
}

/* ---------------------------------------------------------------------------
 * Denial - what the host must and must not be told
 * ---------------------------------------------------------------------------
 */

/*
 * A denied master transmit must not wedge the dongle. Reproduces the
 * failure at radiant_channel.c's "a master advances its slot and nothing
 * else": a master's t_next only advances on a completed transmit, so a slot
 * that never went out used to leave it stuck in the past - pump re-posts the
 * dead instant, scheduler refuses it without calling the backend, refusal
 * completes synchronously, event thread posts the same dead instant again.
 * No fault, no log, the dongle just stops. Under an arbiter, denials are
 * routine (whenever the other stack is on air at the wrong moment); the
 * saving branch keys on slot_kind/!slot_heard rather than the done reason,
 * so DENIED is covered by construction - asserted here rather than assumed.
 */
ZTEST(api, test_a_denied_master_transmit_does_not_wedge)
{
	radiant_time_t first;
	radiant_time_t later;
	uint32_t       arms_at_denial;
	uint32_t       tx_ok_before;
	/* Cumulative across the suite - see the same baseline in
	 * test_a_constant_transmit_offset_moves_the_period_by_exactly_that. */
	uint32_t       missed0;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);

	/* One good slot, so the channel is anchored and transmitting. */
	host_writes_broadcast();
	first = run_one_master_slot();
	tx_ok_before = fake_radio_stats()->arms_tx;
	zassert_true(tx_ok_before > 0u, "setup: nothing was ever transmitted");

	/* Now the arbiter takes the next several slots. force_arm_repeat
	 * covers the synchronous refusal - the harder case, completing inside
	 * the very pass that posted the request. */
	arms_at_denial = fake_radio_arm_count();
	missed0 = radiant_api_stats_get()->slots_missed;
	fake_radio_force_arm_repeat(RADIANT_RADIO_EDENIED, 3u);
	host_writes_broadcast();
	run_virtual_us(4u * (uint64_t)PERIOD_US);
	drain();

	/* The wedge signature is unbounded arm attempts inside one period - a
	 * healthy dongle makes a handful, the hot loop made thousands. Bound
	 * is deliberately loose: a liveness assertion, not a scheduling one. */
	zassert_true(fake_radio_arm_count() - arms_at_denial < 200u,
		     "%u arm attempts in four periods: the post -> refuse -> "
		     "complete -> post loop is back",
		     fake_radio_arm_count() - arms_at_denial);

	zassert_true(radiant_api_stats_get()->slots_denied > 0u,
		     "the denied transmits were not counted as denials");
	zassert_equal(missed0, radiant_api_stats_get()->slots_missed,
		     "a denied master transmit was charged to the miss counter");
	/* A tracked denial is reported as EVENT_CHANNEL_COLLISION; a master's
	 * refused transmit is not receive loss and stays silent. */
	zassert_true(n_msg < MSGLOG_MAX, "the message log filled; counts unsafe");
	zassert_equal(0u,
		      count_channel_events(CH,
					   (uint8_t)RADIANT_WIRE_EVENT_CHANNEL_COLLISION),
		      "a denied master transmit raised EVENT_CHANNEL_COLLISION");

	/* The channel is still due to transmit in the future, not pinned to a
	 * past instant. */
	later = radiant_channel_next_slot(CH);
	zassert_not_equal(RADIANT_TIME_NEVER, later, "the master left the air");
	zassert_true(later > first,
		     "a denied slot left t_next in the past - the wedge");

	/* When the air comes back, so does the master. */
	host_writes_broadcast();
	run_virtual_us(3u * (uint64_t)PERIOD_US);
	zassert_true(fake_radio_stats()->arms_tx > tx_ok_before,
		     "the master never transmitted again after the denials");

	end_of_test();
}

/*
 * A denied tracked window is never an RX_FAIL. EVENT_RX_FAIL says "the
 * window ran and nothing was there"; a denial says "us", and a host acting
 * on it acts wrongly (Zwift tears down a channel that was never in
 * trouble). Twelve denials in a row is 1.5x what RX_FAIL_TO_SEARCH allows in
 * misses, so folding the two together would visibly drop the channel to
 * SEARCHING. The host is told EVENT_CHANNEL_COLLISION instead, as for the
 * scheduler's own drops (ADR 0024 amendment, 2026-11-21).
 */
/*
 * The control, and not optional: "denials add no missed slot" is only
 * meaningful if ordinary empty windows over the same span add the same
 * amount - a quiet tracked channel legitimately misses slots regardless.
 * The claim is that denials are no different, not that the count is zero.
 * (Written as its own test because the original version asserted an
 * absolute zero, failed on an unrelated miss, and cost an afternoon of
 * chasing the wrong mechanisms before anyone compared against no-denial.)
 */
static uint32_t api_tracked_quiet_run(bool deny)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev_a;
	uint32_t                     missed_before;

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(CH));

	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev_a);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "setup: the channel did not acquire");

	missed_before = radiant_api_stats_get()->sched_missed;
	if (deny) {
		fake_radio_force_terminal_repeat(RADIANT_RADIO_STATUS_DENIED, 64u);
	}
	run_virtual_us(12u * (uint64_t)PERIOD_US);
	drain();

	return radiant_api_stats_get()->sched_missed - missed_before;
}

ZTEST(api, test_a_quiet_tracked_channel_misses_the_same_either_way)
{
	uint32_t quiet;

	api_long_match();
	quiet = api_tracked_quiet_run(false);

	end_of_test();
	(void)radiant_ant_stack_reset();
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;

	/* The number itself isn't the assertion; that denying every window
	 * doesn't add to it is - a denial is not a miss. */
	zassert_equal(quiet, api_tracked_quiet_run(true),
		      "denying every window changed how many slots were missed "
		      "(%u quiet). A denial must be invisible to the miss "
		      "accounting, or a busy second stack reads to a host as a "
		      "sensor going away", quiet);

	end_of_test();
}

ZTEST(api, test_a_denied_tracked_window_is_not_reported_as_an_rx_failure)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev_a;
	uint32_t                     denied0;
	uint32_t                     collided0;
	uint32_t                     denied;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(CH));

	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev_a);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "setup: the channel did not acquire");

	/* Cumulative across the suite, so taken as deltas. */
	denied0   = radiant_api_stats_get()->slots_denied;
	collided0 = radiant_api_stats_get()->slots_collided;

	/* Every operation from here on is accepted and then never granted. */
	fake_radio_force_terminal_repeat(RADIANT_RADIO_STATUS_DENIED, 64u);
	run_virtual_us(12u * (uint64_t)PERIOD_US);
	drain();

	/*
	 * Not RX_FAIL, but not silence either: a refused slot is reported as
	 * EVENT_CHANNEL_COLLISION, the event ADR 0024 gives the scheduler's own
	 * drops (owner decision 2026-11-21). Exactly one per refused or dropped
	 * slot, so a host's loss accounting closes: in acc_coex_ble, 88 refused
	 * slots reached the host as nothing and read as unaccounted loss.
	 */
	denied = radiant_api_stats_get()->slots_denied - denied0;
	zassert_true(denied > 0u,
		     "no tracked slot was counted as denied, so this test proved "
		     "nothing");
	zassert_true(n_msg < MSGLOG_MAX, "the message log filled; counts unsafe");
	zassert_equal(denied + (radiant_api_stats_get()->slots_collided - collided0),
		      count_channel_events(CH,
					   (uint8_t)RADIANT_WIRE_EVENT_CHANNEL_COLLISION),
		      "%u denied slots, %u collision events: a refused tracked "
		      "slot must reach the host as EVENT_CHANNEL_COLLISION",
		      denied,
		      count_channel_events(CH,
					   (uint8_t)RADIANT_WIRE_EVENT_CHANNEL_COLLISION));

	/* Miss/RX_FAIL counts are asserted by the control test above, not
	 * here, as a delta (a quiet channel legitimately misses one slot
	 * regardless of denials). What's left here is that the denial reached
	 * the API layer and that sensor-state stayed put. */
	zassert_true(radiant_api_stats_get()->sched_denied > 0u,
		     "no denial ever reached the API layer, so this test proved "
		     "nothing");
	zassert_equal(0u,
		      count_channel_events(CH,
					   (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH),
		      "denials dropped a live channel back to searching");
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "the channel stopped tracking a sensor that never went away");
	zassert_true(radiant_channel_denied_count(CH) > 0u,
		     "the denials were not charged to the channel's guard at all");

	end_of_test();
}

/*
 * The slot that takes a denial run past RADIANT_CHANNEL_DENY_TO_SEARCH returns
 * the channel to search. That slot raises RX_FAIL_GO_TO_SEARCH and nothing
 * else: the wire docs promise a collision is "never also reported as RX_FAIL",
 * and two events for one slot would break a host's loss accounting the other
 * way. Every earlier denied slot is still one EVENT_CHANNEL_COLLISION.
 */
ZTEST(api, test_the_denial_that_returns_a_channel_to_search_raises_one_event)
{
	const struct fake_radio_arm *w;
	uint16_t                     dev_a;
	uint32_t                     coll0;
	uint32_t                     fail0;

	api_long_match();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(CH));

	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev_a);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "setup: the channel did not acquire");

	coll0 = count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_CHANNEL_COLLISION);
	fail0 = count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL);

	/* More periods than DENY_TO_SEARCH, every one refused. Once the channel
	 * is searching, its denied operations are search operations and raise
	 * nothing on this path. */
	fake_radio_force_terminal_repeat(RADIANT_RADIO_STATUS_DENIED, 64u);
	run_virtual_us(((uint64_t)RADIANT_CHANNEL_DENY_TO_SEARCH + 4u) *
		       (uint64_t)PERIOD_US);
	drain();

	zassert_true(n_msg < MSGLOG_MAX, "the message log filled; counts unsafe");
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH),
		      "the denial run never crossed DENY_TO_SEARCH, so this test "
		      "proved nothing (state %d)",
		      (int)radiant_channel_state_get(CH));
	zassert_equal(1u,
		      count_channel_events(CH,
					   (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH),
		      "the return to search must be reported exactly once");
	zassert_equal((uint32_t)RADIANT_CHANNEL_DENY_TO_SEARCH - 1u,
		      count_channel_events(CH,
					   (uint8_t)RADIANT_WIRE_EVENT_CHANNEL_COLLISION) -
			      coll0,
		      "%u collision events for a run of %u denials: the slot "
		      "that returns the channel to search must raise "
		      "RX_FAIL_GO_TO_SEARCH only, not a collision as well",
		      count_channel_events(CH,
					   (uint8_t)RADIANT_WIRE_EVENT_CHANNEL_COLLISION) -
			      coll0,
		      (unsigned int)RADIANT_CHANNEL_DENY_TO_SEARCH);
	zassert_equal(fail0,
		      count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL),
		      "a denied slot was reported as RX_FAIL");

	end_of_test();
}

/* ---------------------------------------------------------------------------
 * The bounded-denial escape
 *
 * The two tests above are ADR 0013's contract for a TRACKED channel: a denial
 * is not a miss, and a denied slot must not wedge a master. They stay exactly
 * as they are. What follows is the SWEEP's half of the same problem, which
 * ADR 0013 leaves open: the sweep is the elastic consumer, a denied window
 * credits zero dwell (correct - it never listened), and therefore the set's
 * owed dwell never falls and the arming authority re-arms the identical chunk
 * forever. MEASURED beside OpenThread: frozen on set 3, ~110 re-arms/s, 22 796
 * chunks placed in 257 s and none completed.
 *
 * These drive radiant_search.c directly rather than through radiant_ant_*, for one
 * reason: api_search is static in radiant_ant.c, so its counters -
 * sets_advanced and denial_escapes, which are the whole assertion - cannot be
 * read from here. The loop below is the arbitrated path this file's
 * api_sched_done() runs, written out: ask for a window, be told it was armed,
 * be told it never opened, report the denial. Everything the escape depends on
 * is in that sequence.
 *
 * NOT #if-guarded on CONFIG_RADIANT_SEARCH_DENIAL_ESCAPE, deliberately.
 * prj.conf here sets the symbol; a configuration that lost it must fail to
 * BUILD rather than quietly drop the two tests that defend the fix.
 * ---------------------------------------------------------------------------
 */

static struct radiant_search denial_search;

static void denial_search_start(void)
{
	struct radiant_search_cfg       cfg;
	struct radiant_search_id_filter want;

	memset(&denial_search, 0, sizeof(denial_search));
	radiant_search_cfg_default(&cfg);
	zassert_equal(RADIANT_SEARCH_OK,
		      radiant_search_init(&denial_search, &cfg, NULL, NULL));

	/* A pure wildcard ACQUIRE with no deadline: the escape is about
	 * coverage, and a finite timeout would end the run for the unrelated
	 * reason radiant_search_note_denied()'s first job already handles. */
	memset(&want, 0, sizeof(want));
	zassert_equal(RADIANT_SEARCH_OK,
		      radiant_search_begin(&denial_search, CH,
					   RADIANT_SEARCH_MODE_ACQUIRE, &want,
					   0u, RADIANT_SEARCH_TIMEOUT_NONE));
}

/* One turn of the loop. denied = the arbiter refused the chunk (never opened,
 * credits nothing); otherwise the chunk ran to its close and credits the whole
 * remaining dwell. Returns false if no window was wanted. */
static bool denial_search_turn(radiant_time_t now, bool denied)
{
	struct radiant_search_window w;

	if (radiant_search_window(&denial_search, now, &w) != RADIANT_SEARCH_OK) {
		return false;
	}
	radiant_search_armed(&denial_search, RADIANT_SEARCH_OP_EXTERNAL,
			     w.t_open, w.t_close);
	if (denied) {
		radiant_search_on_done(&denial_search, false, false, 0u);
		radiant_search_note_denied(&denial_search,
					   RADIANT_API_HOUSEKEEP_MS * 1000u);
	} else {
		radiant_search_on_done(&denial_search, true, true, w.t_close);
	}
	return true;
}

/*
 * THE LIVELOCK ITSELF. Every window denied, forever. Pre-fix this run leaves
 * sets_advanced at 1 no matter how many turns it takes - the sweep is pinned
 * to the set it started on and every device outside it is undiscoverable.
 *
 * 256 turns is four times the 64-denial bound one set costs, so a pass here
 * means the sweep left at least two sets while getting no air at all.
 */
ZTEST(api, test_a_totally_denied_sweep_still_leaves_its_set)
{
	const struct radiant_search_stats *ss;
	uint32_t                           i;

	denial_search_start();

	for (i = 0u; i < 256u; i++) {
		zassert_true(denial_search_turn((radiant_time_t)i * 1000u, true),
			     "the sweep stopped asking for windows at turn %u",
			     i);
	}

	ss = radiant_search_get_stats(&denial_search);

	/* sets_advanced counts the first selection too, so ">= 3" is "two real
	 * advances". Frozen is exactly 1. */
	zassert_true(ss->sets_advanced >= 3u,
		     "sets_advanced=%u after 256 denied windows: the sweep is "
		     "still pinned to the set it started on - a chunk that is "
		     "always denied credits zero dwell, so dwell_remaining "
		     "never falls and the identical chunk is re-armed forever",
		     (unsigned int)ss->sets_advanced);

	zassert_true(ss->denial_escapes > 0u,
		     "the sets advanced without a single denial escape, so "
		     "something other than the fix moved the sweep and this "
		     "test is proving the wrong thing");

	/* And nothing pretended to hear anything on the way out. */
	zassert_equal(0u, ss->frames_ok);

	api_assert_no_viol();
}

/*
 * THE CONTROL, and it is the half that keeps the escape honest. A sweep that
 * is denied often but still gets air must escape ZERO times: the credited
 * quantum is dwell that was never listened to, so paying it for a merely slow
 * sweep would quietly shrink real coverage on every contended run.
 *
 * Seven denials between credited windows - one short of the run length - is
 * the tightest interleaving that must still produce nothing.
 */
ZTEST(api, test_a_sweep_that_still_gets_air_never_escapes)
{
	const struct radiant_search_stats *ss;
	uint32_t                           turn = 0u;
	uint32_t                           set;
	uint32_t                           d;

	denial_search_start();

	for (set = 0u; set < 6u; set++) {
		for (d = 0u; d < (uint32_t)RADIANT_SEARCH_DENIAL_ESCAPE_RUN - 1u;
		     d++) {
			zassert_true(denial_search_turn(
					     (radiant_time_t)turn * 1000u, true));
			turn++;
		}
		zassert_true(denial_search_turn((radiant_time_t)turn * 1000u,
						false));
		turn++;
	}

	ss = radiant_search_get_stats(&denial_search);

	zassert_equal(0u, ss->denial_escapes,
		      "%u escapes from a sweep that was never denied %u times "
		      "in a row: a real credit must reset the run, or every "
		      "contended session pays coverage for a sweep that was "
		      "not stuck",
		      (unsigned int)ss->denial_escapes,
		      (unsigned int)RADIANT_SEARCH_DENIAL_ESCAPE_RUN);

	/* Not vacuous: the credited windows really did move the sweep, so the
	 * zero above is a decision and not a sweep that never ran. */
	zassert_true(ss->sets_advanced >= 6u,
		     "sets_advanced=%u - the credited windows did not advance "
		     "the sweep, so this control asserted nothing",
		     (unsigned int)ss->sets_advanced);

	api_assert_no_viol();
}

/*
 * A denied chunk must also push back the search TIMEOUT, through radiant_ant_* with a
 * finite timeout - the production shape the two tests above step around. The
 * timeout that fires is the channel layer's; the search module is started with
 * none, so crediting only the module's deadline left a contended channel to
 * time out on pure wall clock.
 */
ZTEST(api, test_a_denied_search_chunk_pushes_back_the_search_timeout)
{
	radiant_time_t deadline;
	radiant_time_t t0;
	radiant_time_t pushed;
	uint32_t       denied_before;
	uint32_t       denied;

	zassert_ok(radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_ok(radiant_ant_channel_assign(CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 0u, 0u));
	zassert_ok(radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_ok(radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_ok(radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_ok(radiant_ant_channel_search_timeout_set(CH, 1u)); /* 2.5 s */
	zassert_ok(radiant_ant_channel_open(CH));

	deadline = radiant_channel_search_deadline(CH);
	zassert_not_equal(RADIANT_TIME_NEVER, deadline,
			  "setup: the search has no deadline to extend");

	denied_before = radiant_api_stats_get()->sched_denied;
	t0 = radiant_radio_now();
	fake_radio_force_terminal_repeat(RADIANT_RADIO_STATUS_DENIED, 16u);
	run_virtual_us(1000000u); /* well inside the 2.5 s */
	fake_radio_force_terminal_repeat(RADIANT_RADIO_STATUS_DENIED, 0u);
	denied = radiant_api_stats_get()->sched_denied - denied_before;
	pushed = radiant_channel_search_deadline(CH) - deadline;

	zassert_true(denied > 0u,
		     "no denial reached the API layer, so this test proved "
		     "nothing");
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH));
	zassert_true(pushed > 0u,
		     "%u denied chunks did not push the search timeout back: "
		     "under contention the channel times out on wall clock it "
		     "never got to listen in",
		     (unsigned int)denied);
	/* Never more than one retry interval each, nor more wall clock than
	 * the denials spanned plus the first one's interval. */
	zassert_true(pushed <= (radiant_time_t)denied *
				       RADIANT_API_HOUSEKEEP_MS * 1000u,
		     "pushed %u us for %u denials", (unsigned int)pushed,
		     (unsigned int)denied);
	zassert_true(pushed <= (radiant_radio_now() - t0) +
				       RADIANT_API_HOUSEKEEP_MS * 1000u,
		     "pushed %u us, more than the clock moved",
		     (unsigned int)pushed);

	end_of_test();
}

/*
 * An arbiter re-places a refused chunk at its own lead, well inside one retry
 * interval, and can refuse it every time. A fixed credit per denial then runs
 * the deadline away faster than the clock and the search never times out.
 */
ZTEST(api, test_rapid_denials_postpone_the_search_timeout_but_never_stop_it)
{
	radiant_time_t deadline;
	radiant_time_t now;
	const uint32_t credit = RADIANT_API_HOUSEKEEP_MS * 1000u;

	zassert_ok(radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_ok(radiant_ant_channel_assign(CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 0u, 0u));
	zassert_ok(radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_ok(radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_ok(radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_ok(radiant_ant_channel_search_timeout_set(CH, 1u)); /* 2.5 s */
	zassert_ok(radiant_ant_channel_open(CH));

	deadline = radiant_channel_search_deadline(CH);
	zassert_not_equal(RADIANT_TIME_NEVER, deadline);
	now = radiant_radio_now();

	/* The first denial has no predecessor and takes a whole interval;
	 * the next ten arrive 10 ms apart and may take only those 10 ms. */
	for (unsigned int i = 0u; i <= 10u; i++) {
		radiant_channel_search_note_denied(now + i * 10000u, credit);
	}
	zassert_equal(deadline + credit + 10u * 10000u,
		      radiant_channel_search_deadline(CH),
		      "eleven denials over 100 ms pushed the timeout %u us",
		      (unsigned int)(radiant_channel_search_deadline(CH) -
				     deadline));

	end_of_test();
}

/*
 * Capping each credit at the clock only stops the deadline outrunning time:
 * denials every 10 ms still move it exactly as fast as time moves, and a 2.5 s
 * search stayed open 60 s with 2.55 s still to go. The total is capped at the
 * search's own budget, so a search that never gets the air still ends.
 */
ZTEST(api, test_a_search_denied_every_chunk_still_times_out)
{
	const struct fake_radio_arm *w;
	radiant_time_t deadline;
	radiant_time_t end;
	radiant_time_t now;
	const uint32_t step = 10000u;
	const uint32_t credit = RADIANT_API_HOUSEKEEP_MS * 1000u;
	/* Low priority defaults to 0 ticks, so this is the whole budget. */
	const radiant_time_t budget = radiant_channel_search_ticks_to_us(1u);

	zassert_ok(radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_ok(radiant_ant_channel_assign(CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 0u, 0u));
	zassert_ok(radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_ok(radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_ok(radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_ok(radiant_ant_channel_search_timeout_set(CH, 1u)); /* 2.5 s */
	zassert_ok(radiant_ant_channel_open(CH));

	deadline = radiant_channel_search_deadline(CH);
	zassert_not_equal(RADIANT_TIME_NEVER, deadline);
	now = radiant_radio_now();

	/* Sixty seconds of denials, 10 ms apart. */
	for (uint32_t i = 0u; i <= 6000u; i++) {
		radiant_channel_search_note_denied(now + (radiant_time_t)i * step,
						   credit);
	}
	zassert_equal(deadline + budget, radiant_channel_search_deadline(CH),
		      "60 s of denials pushed a %u us search back %u us",
		      (unsigned int)budget,
		      (unsigned int)(radiant_channel_search_deadline(CH) -
				     deadline));
	zassert_true(radiant_channel_search_deadline(CH) <
			     now + 6000u * (radiant_time_t)step,
		     "the search would still be open after 60 s of denials");

	/* And the tick acts on that deadline: still searching just short of
	 * it, timed out and closed exactly once just past it. The radio is
	 * kept refusing so housekeeping runs with it idle. */
	end = radiant_channel_search_deadline(CH);
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(w);
	fake_radio_force_arm_repeat(RADIANT_RADIO_EBUSY, 1000u);
	fake_radio_advance_past_close(w->t_close);
	fake_radio_advance_to(end - 200000u);
	run_housekeeping();
	drain();
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH),
		      "the search ended before its deadline");
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_RX_SEARCH_TIMEOUT));

	fake_radio_advance(400000u);
	run_housekeeping();
	drain();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_RX_SEARCH_TIMEOUT),
		      "the deadline passed and the search never timed out");

	/* The close parks in CLOSING until the operation still attributed to
	 * the channel delivers its terminal; CHANNEL_CLOSED follows that. An
	 * EBUSY refusal is transient by contract, so the scheduler keeps that
	 * request queued: let the radio take it. */
	fake_radio_force_arm_repeat(RADIANT_RADIO_OK_RC, 0u);
	run_virtual_us(1000000u);
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_RX_SEARCH_TIMEOUT));
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_CHANNEL_CLOSED),
		      "timed out but never closed, state %u",
		      (unsigned int)radiant_channel_state_get(CH));

	end_of_test();
}

/*
 * Acknowledged data stays reported as acknowledged data, and a truncated
 * inbound burst doesn't turn every later exchange into a burst. in_pkts is
 * only cleared on a packet carrying LAST, so a burst whose final packet is
 * missed used to leave it non-zero forever, misreporting every later
 * message as MESG_BURST_DATA - a host-facing lie. The abandoned-burst
 * watchdog now clears it.
 */
ZTEST(api, test_the_second_acknowledged_data_is_reported_as_acknowledged_data)
{
	uint8_t        frame[AIR_LEN];
	radiant_time_t t_tx;
	uint32_t       i;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);

	for (i = 0u; i < 2u; i++) {
		host_writes_broadcast();
		t_tx = run_one_master_slot();

		(void)build_peer_frame(frame, RADIANT_CTRL_BURST_LAST_SEQ0,
				       peer_payload);
		zassert_equal(RADIANT_RADIO_OK_RC,
			      fake_radio_air_frame(t_tx +
						   RADIANT_TRANSFER_SLOT_REPLY_US,
						   frame, AIR_LEN));
		fake_radio_advance_past_tx(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
				      RADIANT_TRANSFER_REPLY_US);
	}

	drain();
	zassert_equal(2u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "the second acknowledged message was reported as "
		      "something else");
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID));

	/* A burst that stops after its first packet: 0x82 isn't LAST, so
	 * in_pkts goes to one and nothing on the air clears it. */
	host_writes_broadcast();
	t_tx = run_one_master_slot();
	(void)build_peer_frame(frame, RADIANT_CTRL_BURST_SEQ0, peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US,
					   frame, AIR_LEN));
	fake_radio_advance_past_tx(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
			      RADIANT_TRANSFER_REPLY_US);
	drain();
	zassert_equal(1u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID),
		      "the truncated burst's first packet was not reported as "
		      "burst data");

	/* The peer never sends the next packet. The master follows the burst,
	 * repeats its acknowledgement twenty times (~66 ms) and then reports
	 * the burst failed: once, and in_pkts starts again from 0. The
	 * abandoned-burst watchdog behind it must not report it a second
	 * time. */
	fake_radio_advance(((uint64_t)RADIANT_API_XFER_WATCHDOG_MS * 1000u) + 1000u);
	api_housekeep_passes();
	drain();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_RX_FAILED),
		      "the truncated burst must raise RX_FAILED exactly once");

	host_writes_broadcast();
	t_tx = run_one_master_slot();
	(void)build_peer_frame(frame, RADIANT_CTRL_BURST_LAST_SEQ0, peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US,
					   frame, AIR_LEN));
	fake_radio_advance_past_tx(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
			      RADIANT_TRANSFER_REPLY_US);
	drain();

	zassert_equal(3u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "an acknowledged message after a truncated burst was "
		      "still reported as burst data");
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_RX_FAILED));

	end_of_test();
}

/* Zwift opens a bidirectional slave with a wildcard transmission type. */
static uint16_t fec_acquire_with_period(uint8_t trans_type, bool wildcard, uint16_t period)
{
	const struct fake_radio_arm *w;
	uint16_t number;

	zassert_ok(radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_ok(radiant_ant_channel_assign(CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 0u, 0u));
	zassert_ok(radiant_ant_channel_id_set(CH, wildcard ? 0u : 0xCC00u,
				     wildcard ? 0u : 0x11u, trans_type));
	zassert_ok(radiant_ant_channel_period_set(CH, period));
	zassert_ok(radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_ok(radiant_ant_channel_open(CH));
	w = armed_search_window();
	air_device(w, 0u, 0xCC00u, 0x11u, 1000u, &number);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));
	run_housekeeping();
	return number;
}

static uint16_t fec_acquire(uint8_t trans_type, bool wildcard)
{
	return fec_acquire_with_period(trans_type, wildcard, 8192u);
}

/*
 * Bench 2026-12-21 (B3): an aero panel rebooted, its channel dropped to
 * search, and a command's bursts were posted for a slot in the past - the
 * clock of a searching channel stands still, and the projection onto its grid
 * gives up after 16 periods. Each was accepted and MISSED at once, the sender
 * offered the next, and each post replaced the scan chunk: 5995 attempts in
 * 30 s, none on the air, and no reacquisition while they lasted.
 *
 * In reach of its old grid a searching channel still sends (owner ruling 76).
 * Past it the burst is refused with nothing posted and the sweep untouched,
 * and it is taken, on the new grid, once the channel tracks again.
 */
ZTEST(api, test_a_burst_past_its_old_grid_is_refused_until_the_channel_tracks)
{
	static uint8_t blk[8] = { 0xC1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u };
	const uint8_t seg = RADIANT_ANT_BURST_SEGMENT_START | RADIANT_ANT_BURST_SEGMENT_END;
	const struct fake_radio_arm *w;
	const struct fake_radio_arm *tx;
	radiant_time_t slot;
	radiant_time_t now;
	uint16_t number;
	uint32_t failed;
	unsigned int i;

	(void)fec_acquire(0u, true);
	for (i = 0u; i < 32u &&
		     radiant_channel_state_get(CH) == RADIANT_CH_STATE_TRACKING; i++) {
		w = last_arm_of(FAKE_RADIO_ARM_RX);
		zassert_not_null(w);
		fake_radio_advance_past_close(w->t_close);
		drain();
		api_housekeep_passes();
	}
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH));

	/* In reach: sent on the old grid, and it fails unanswered. */
	slot = radiant_channel_next_slot(CH);
	zassert_ok(radiant_ant_burst_tx(CH, 8u, blk, seg));
	tx = last_arm_of(FAKE_RADIO_ARM_TX);
	zassert_not_null(tx);
	zassert_true(tx->t_sync_at > radiant_radio_now(), "posted in the past");
	zassert_equal(0u, (tx->t_sync_at - slot - RADIANT_TRANSFER_SLOT_REPLY_US) % PERIOD_US,
		      "off the old grid");
	fake_radio_advance(2u * PERIOD_US);
	drain();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));

	for (i = 0u; i < 20u; i++) {
		fake_radio_advance(PERIOD_US);
		drain();
		api_housekeep_passes();
	}
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH));
	w = armed_search_window();
	failed = count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED);
	for (i = 0u; i < 5u; i++) {
		zassert_equal((radiant_ant_err_t)RADIANT_WIRE_TRANSFER_IN_ERROR,
			      radiant_ant_burst_tx(CH, 8u, blk, seg),
			      "a burst with no slot to go in was taken");
		drain();
	}
	zassert_equal(failed, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "a refused burst raised an event");
	zassert_false(w->terminated, "a refused burst cut the sweep");

	/* The component is back, on a phase of its own. */
	now = radiant_radio_now();
	air_device(w, 0u, 0xCC00u, 0x11u,
		   (now > w->t_open ? (uint32_t)(now - w->t_open) : 0u) + 1000u, &number);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "the search did not reacquire");
	slot = radiant_channel_next_slot(CH);
	zassert_ok(radiant_ant_burst_tx(CH, 8u, blk, seg), "refused while tracking");
	/* It waits for the master's frame, and goes without it (decision 14). */
	fake_radio_advance_to(slot + RADIANT_TRANSFER_SLOT_REPLY_US - 100u);
	tx = last_arm_of(FAKE_RADIO_ARM_TX);
	zassert_not_null(tx);
	zassert_equal(slot + RADIANT_TRANSFER_SLOT_REPLY_US, tx->t_sync_at,
		      "not in the reacquired master's next slot");
	fake_radio_advance(2u * PERIOD_US);
	drain();
	end_of_test();
}

static void fec_exchange(uint16_t number, uint8_t reply_ctrl, bool reply)
{
	const struct fake_radio_arm *w = last_arm_of(FAKE_RADIO_ARM_RX);
	const struct fake_radio_arm *tx;
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	radiant_time_t sync = w->t_open + (w->t_close - w->t_open) / 2u;
	uint8_t n = fake_radio_build_ant_frame(frame, number, 0x11u, 5u, peer_payload);

	zassert_ok(fake_radio_air_frame(sync, frame, n));
	fake_radio_advance_to(sync + 1000u);
	tx = last_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);
	zassert_not_null(tx, "slave did not transmit in the received slot");
	zassert_equal(sync + RADIANT_TRANSFER_SLOT_REPLY_US, tx->t_sync_at);
	zassert_equal(5u, tx->body[0], "transfer retained wildcard transmission type");
	zassert_equal((uint8_t)number, tx->addr[2]);
	zassert_equal((uint8_t)(number >> 8), tx->addr[3]);
	zassert_equal(0x11u, tx->addr[4]);
	zassert_mem_equal(peer_payload, &tx->body[2], 8u);
	if (reply) {
		frame[6] = reply_ctrl;
		zassert_ok(fake_radio_air_frame(tx->t_sync_at + RADIANT_TRANSFER_REPLY_US,
					       frame, n));
	}
	fake_radio_advance_past_close(tx->t_sync_at + RADIANT_TRANSFER_REPLY_US +
			      RADIANT_TRANSFER_ACK_GUARD_US + 999u);
	drain();
}

static void fec_success_case(uint8_t trans_type, bool wildcard)
{
	uint16_t number = fec_acquire(trans_type, wildcard);
	uint32_t before = count_msgs(RADIANT_WIRE_MESG_BROADCAST_DATA_ID);
	uint32_t misses = count_channel_events(CH, RADIANT_WIRE_EVENT_RX_FAIL);

	for (unsigned int i = 0u; i < 3u; i++) {
		uint32_t arms = count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);
		const struct fake_radio_arm *w = last_arm_of(FAKE_RADIO_ARM_RX);
		if (i == 1u) {
			fake_radio_advance_to(w->t_open - 10u);
		} else if (i == 2u) {
			fake_radio_advance_to(w->t_open + 10u);
		}
		zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
		zassert_equal(arms, count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0),
			      "queueing cancelled tracking to transmit early");
		zassert_equal(RADIANT_WIRE_TRANSFER_IN_PROGRESS,
			      radiant_ant_acknowledge_message_tx(CH, 8u, bcast_payload));
		fec_exchange(number, RADIANT_CTRL_ACK_LAST_SEQ1, true);
		zassert_equal(i + 1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED));
		zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
		zassert_true(radiant_sched_pending(CH), "tracking was not resumed");
	}
	zassert_equal(before + 3u, count_msgs(RADIANT_WIRE_MESG_BROADCAST_DATA_ID));
	zassert_equal(misses, count_channel_events(CH, RADIANT_WIRE_EVENT_RX_FAIL));
	end_of_test();
}

ZTEST(api, test_fec_slave_resolves_wildcard_transmission_type)
{
	api_long_match();
	fec_success_case(0u, false);
}

ZTEST(api, test_fec_slave_resolves_fully_wildcard_identity)
{
	api_long_match();
	fec_success_case(0u, true);
}

ZTEST(api, test_fec_slave_with_pinned_identity_completes)
{
	api_long_match();
	fec_success_case(5u, false);
}

/*
 * The transmission-type check reads the channel's ID as radiant_channel_id_get()
 * gives it: the acquired type once a wildcard has resolved, the configured one
 * otherwise. Zwift's FE-C slave names the device and wildcards the type
 * (`configured` 0), the self channels' re-pin names all three (5): either
 * way, once tracking at 5, a type-6 frame is another sensor's. The device is
 * named, so the sweep never brings it to air_clean_tt() as a wildcard would.
 */
static void named_device_drops_another_type_run(uint8_t configured)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	uint16_t number = fec_acquire(configured, false);
	uint16_t dev;
	uint8_t  dtype;
	uint8_t  ttype;
	uint32_t foreign;

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_get(CH, &dev, &dtype, &ttype));
	zassert_equal(5u, ttype, "setup: the channel is not tracking at type 5");
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;
	foreign = s->rx_ttype_mismatch;

	(void)air_clean_tt(number, 0x11u, RADIANT_CTRL_BROADCAST, 6u);
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "configured type %u: another sensor's frame reached the "
		      "host", (unsigned int)configured);
	zassert_equal(foreign + 1u, s->rx_ttype_mismatch);

	/* Control. */
	(void)air_clean_tt(number, 0x11u, RADIANT_CTRL_BROADCAST, 5u);
	zassert_equal(1u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "configured type %u: control frame not delivered",
		      (unsigned int)configured);
	zassert_equal(foreign + 1u, s->rx_ttype_mismatch);

	end_of_test();
}

ZTEST(api, test_a_wildcard_type_drops_another_type_once_acquired)
{
	api_long_match();
	named_device_drops_another_type_run(0u);
}

ZTEST(api, test_a_wildcard_type_drops_another_type_once_acquired_short_match)
{
	zassert_true(radiant_radio_caps_get()->filter_wildcard_dev);
	named_device_drops_another_type_run(0u);
}

ZTEST(api, test_a_configured_type_drops_a_mismatch)
{
	api_long_match();
	named_device_drops_another_type_run(5u);
}

ZTEST(api, test_a_configured_type_drops_a_mismatch_short_match)
{
	zassert_true(radiant_radio_caps_get()->filter_wildcard_dev);
	named_device_drops_another_type_run(5u);
}

ZTEST(api, test_fec_slave_no_ack_and_wrong_ack_recover_once)
{
	uint16_t number;
	uint32_t no_ack;
	uint32_t bad_ack;

	api_long_match();
	number = fec_acquire(0u, false);
	no_ack = radiant_api_stats_get()->xfer_no_ack;
	bad_ack = radiant_api_stats_get()->xfer_bad_ack;
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	fec_exchange(number, 0u, false);
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	zassert_equal(no_ack + 1u, radiant_api_stats_get()->xfer_no_ack);
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	fec_exchange(number, RADIANT_CTRL_ACK_LAST_SEQ0, true);
	zassert_equal(2u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	zassert_equal(bad_ack + 1u, radiant_api_stats_get()->xfer_bad_ack);
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	fec_exchange(number, RADIANT_CTRL_ACK_LAST_SEQ1, true);
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED));
	end_of_test();
}

ZTEST(api, test_fec_pending_close_fails_once_and_reset_discards_pending)
{
	api_long_match();
	(void)fec_acquire(0u, false);
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	end_of_test();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	zassert_ok(radiant_ant_channel_unassign(CH));
	(void)fec_acquire(0u, true);
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	zassert_ok(radiant_ant_stack_reset());
	fake_radio_advance(1000000u);
	drain();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	zassert_true(fake_radio_is_idle());
}

/*
 * Close with the engine's transmit only QUEUED, never armed (review
 * 2026-10-31, A12-2/A16-3, O2 SF-1). radiant_transfer_abort() parks the
 * engine in ABORTING and relies on the cancelled op's terminal - but nothing
 * of ours was armed, and radiant_sched_cancel() is silent. The TX_FAILED used
 * to come from the 500 ms watchdog, after CHANNEL_CLOSED and counted as a
 * fault - or never, if the host unassigned first.
 */
ZTEST(api, test_fec_close_with_a_queued_transfer_fails_it_once_without_the_watchdog)
{
	uint16_t number;
	uint32_t wd;
	const struct fake_radio_arm *w;
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	radiant_time_t sync;
	uint8_t n;

	api_long_match();
	number = fec_acquire(0u, false);
	wd = radiant_api_stats_get()->xfer_watchdogs;
	w = last_arm_of(FAKE_RADIO_ARM_RX);

	zassert_not_null(w, "setup: no tracked window armed");
	sync = w->t_open + (w->t_close - w->t_open) / 2u;
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));

	/* The master's frame opens the slot; the engine's transmit arm is then
	 * refused, so its request stays queued in the scheduler. */
	n = fake_radio_build_ant_frame(frame, number, 0x11u, 5u, peer_payload);
	zassert_ok(fake_radio_air_frame(sync, frame, n));
	fake_radio_force_arm_repeat(RADIANT_RADIO_EBUSY, 1000u);
	fake_radio_advance_to(sync + 500u);
	zassert_equal(0u, count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0),
		      "setup: the engine's transmit was armed after all");
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "setup: the transfer finished before the close");

	zassert_ok(radiant_ant_channel_close(CH));
	drain();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "a close with a queued transfer gave it no outcome inside "
		      "the close - the host can unassign before the watchdog");
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_CHANNEL_CLOSED));
	zassert_equal(wd, radiant_api_stats_get()->xfer_watchdogs,
		      "the transfer was finished by the watchdog, not the close");

	fake_radio_force_arm_repeat(RADIANT_RADIO_OK_RC, 0u);
	fake_radio_advance(1000000u);
	run_housekeeping();
	drain();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "the transfer was reported twice");
	zassert_equal(wd, radiant_api_stats_get()->xfer_watchdogs);

	zassert_ok(radiant_ant_channel_unassign(CH));
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	end_of_test();
}

ZTEST(api, test_fec_pending_without_an_opener_expires_once)
{
	api_long_match();
	(void)fec_acquire(0u, false);
	uint32_t expired = radiant_api_stats_get()->xfer_no_opener;
	const struct fake_radio_arm *w = last_arm_of(FAKE_RADIO_ARM_RX);

	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	/* Let one genuinely empty window end, then prevent further arms so
	 * housekeeping, rather than a fabricated peer, expires the command. */
	fake_radio_force_arm_repeat(RADIANT_RADIO_EBUSY, 100u);
	fake_radio_advance_past_close(w->t_close);
	/* Past the opener budget, derived rather than hard-coded: FE-C's 8192
	 * counts times the slots it is allowed, plus a margin. */
	fake_radio_advance((uint64_t)RADIANT_API_ACK_OPENER_PERIODS *
			   radiant_channel_counts_to_us(8192u) + 100000u);
	run_housekeeping();
	drain();
	zassert_equal(expired + 1u, radiant_api_stats_get()->xfer_no_opener);
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	zassert_equal(0u, count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0));
	end_of_test();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
}

/* On a slow channel the allowance is the periods, not the 500 ms floor. */
ZTEST(api, test_fec_pending_watchdog_allows_slow_channel_periods_past_the_floor)
{
	api_long_match();
	(void)fec_acquire_with_period(0u, false, 32768u);
	const struct fake_radio_arm *w = last_arm_of(FAKE_RADIO_ARM_RX);

	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	fake_radio_force_arm_repeat(RADIANT_RADIO_EBUSY, 100u);
	fake_radio_advance_past_close(w->t_close);
	fake_radio_advance(600000u);
	run_housekeeping();
	drain();
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "the 500 ms floor truncated the per-period pending allowance");
	zassert_equal(RADIANT_WIRE_TRANSFER_IN_PROGRESS,
		      radiant_ant_acknowledge_message_tx(CH, 8u, bcast_payload));
	/* Period 32768 is one second; run out the rest of the allowance. */
	fake_radio_advance((uint64_t)RADIANT_API_ACK_OPENER_PERIODS * 1000000u);
	run_housekeeping();
	drain();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	end_of_test();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
}

/*
 * Zwift sends an absolute grade every ~1.01 s and never retries. With a
 * two-slot budget at FE-C's 250 ms period, 38 of 146 commands in one capture
 * (26%) expired with no opener - 0.53^2 at the trainer's measured loss. The
 * third slot is the one this test airs the master in.
 */
static void test_fec_pending_command_survives_two_missed_master_slots_run(void)
{
	uint16_t number;
	const struct fake_radio_arm *w;
	radiant_time_t t_q;
	uint32_t skipped = 0u;

	number = fec_acquire(0u, false);

	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	t_q = radiant_radio_now();

	/* Every master slot that falls inside the old 500 ms budget is empty.
	 * Virtual time is frozen across the sleeps, so housekeeping runs at
	 * exactly the instant each window ended. */
	for (;;) {
		w = last_arm_of(FAKE_RADIO_ARM_RX);
		zassert_not_null(w);
		zassert_false(w->terminated, "setup: no tracked window armed");
		if (w->t_open > t_q + (radiant_time_t)RADIANT_API_XFER_WATCHDOG_MS * 1000u) {
			break;
		}
		fake_radio_advance_past_close(w->t_close);
		drain();
		api_housekeep_passes();
		skipped++;
	}
	zassert_equal(2u, skipped, "setup: %u master slots were missed, not two",
		      (unsigned)skipped);

	fake_radio_advance_to(w->t_open - 10u);
	api_housekeep_passes();
	drain();
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "the command expired after two missed master slots, before "
		      "the third could open it");

	fec_exchange(number, RADIANT_CTRL_ACK_LAST_SEQ1, true);
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED));
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	end_of_test();
}

ZTEST(api, test_fec_pending_command_survives_two_missed_master_slots)
{
	api_long_match();
	test_fec_pending_command_survives_two_missed_master_slots_run();
}

/* The shipping short match (ADR 0022): the same scenario through one
 * wild_last search window (backend drift item 7 review). */
ZTEST(api, test_fec_pending_command_survives_two_missed_master_slots_short_match)
{
	zassert_true(radiant_radio_caps_get()->filter_wildcard_dev);
	test_fec_pending_command_survives_two_missed_master_slots_run();
}

/* Index in msglog of the first such channel event, or -1. */
static int32_t channel_event_index(uint8_t ch, uint8_t code)
{
	uint32_t i;

	for (i = 0u; i < n_msg && i < MSGLOG_MAX; i++) {
		if (msglog[i].id == (uint8_t)RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
		    msglog[i].len >= 3u && msglog[i].data[0] == ch &&
		    msglog[i].data[1] == (uint8_t)RADIANT_WIRE_MESG_EVENT_ID &&
		    msglog[i].data[2] == code) {
			return (int32_t)i;
		}
	}
	return -1;
}

/*
 * TODO item 3, first half. A searching channel can't open a held command's
 * slot, so the command fails when the channel drops to search instead of at
 * its deadline, and the host's next command is accepted at once (the MPSL
 * ride lost a page 0x37 behind an expiring 0x33). Order as the Garmin's:
 * GO_TO_SEARCH, then TX_FAILED. The command goes in two windows before the
 * eighth miss, so its three-period budget straddles the drop.
 */
ZTEST(api, test_fec_pending_fails_at_go_to_search)
{
	api_long_match();
	(void)fec_acquire(0u, false);
	const struct radiant_api_stats *st = radiant_api_stats_get();
	uint32_t lost = st->xfer_pending_lost_track;
	uint32_t expired = st->xfer_no_opener;
	radiant_time_t deadline = 0u;
	unsigned int empty = 0u;
	int32_t i_search;
	int32_t i_failed;

	while (radiant_channel_state_get(CH) == RADIANT_CH_STATE_TRACKING) {
		const struct fake_radio_arm *w = last_arm_of(FAKE_RADIO_ARM_RX);

		zassert_true(empty < 2u * RADIANT_CHANNEL_RX_FAIL_TO_SEARCH,
			     "setup: the channel never dropped to search");
		zassert_not_null(w);
		zassert_false(w->terminated, "setup: no tracked window armed");
		if (empty == RADIANT_CHANNEL_RX_FAIL_TO_SEARCH - 2u) {
			zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
			deadline = radiant_radio_now() +
				   (radiant_time_t)RADIANT_API_ACK_OPENER_PERIODS *
					   radiant_channel_counts_to_us(8192u);
		}
		fake_radio_advance_past_close(w->t_close);
		drain();
		api_housekeep_passes();
		empty++;
	}
	drain();
	zassert_equal(RADIANT_CHANNEL_RX_FAIL_TO_SEARCH, empty,
		      "setup: %u empty windows to search", empty);
	zassert_true(deadline != 0u && radiant_radio_now() < deadline,
		     "setup: the drop to search came after the deadline");

	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "the held command was not failed at GO_TO_SEARCH");
	i_search = channel_event_index(CH, RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH);
	i_failed = channel_event_index(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED);
	zassert_true(i_search >= 0 && i_failed > i_search,
		     "TX_FAILED (%d) must follow GO_TO_SEARCH (%d), as the "
		     "Garmin orders them", i_failed, i_search);
	zassert_equal(lost + 1u, st->xfer_pending_lost_track);
	zassert_equal(expired, st->xfer_no_opener,
		      "a drop to search was counted as an expiry");
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, bcast_payload),
		   "the next command was refused behind the failed one");

	/* Past the first command's deadline, inside the second's: the first
	 * must not be reported again. */
	fake_radio_advance_to(deadline + 10000u);
	drain();
	api_housekeep_passes();
	drain();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "the first command was failed again at its old deadline");
	zassert_equal(expired, st->xfer_no_opener);
	end_of_test();
	/* The second command, held while searching, ends once, at the close. */
	zassert_equal(2u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
}

/* Drop a tracking channel to search at once, as eight misses would. */
static void drop_to_search(uint8_t ch)
{
	(void)radiant_sched_cancel(ch);
	for (unsigned int i = 0u; i < RADIANT_CHANNEL_RX_FAIL_TO_SEARCH; i++) {
		(void)radiant_channel_on_slot_missed(ch, radiant_radio_now());
	}
	drain();
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(ch),
		      "setup: channel %u did not drop to search", ch);
	/* The pump puts the channel back in the sweep. */
	api_housekeep_passes();
}

/* Run out the sweep chunk in flight, so the next one is armed with the
 * channels searching now (a chunk keeps the set it was armed with). */
static void next_sweep_chunk(void)
{
	const struct fake_radio_arm *w = armed_search_window();

	fake_radio_advance_past_close(w->t_close);
	drain();
	api_housekeep_passes();
}

#define FEC_CH 1u

/* Zwift's layout: a background scan on CH, which as the lowest searching
 * channel carries the sweep, and an FE-C slave on FEC_CH, which acquires
 * from it and is never the carrier. */
static uint16_t fec_acquire_beside_scan(void)
{
	const struct fake_radio_arm *w;
	uint16_t number;

	open_background_scan_channel();
	zassert_ok(radiant_ant_channel_assign(FEC_CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 0u, 0u));
	zassert_ok(radiant_ant_channel_id_set(FEC_CH, 0u, 0x11u, 0u));
	zassert_ok(radiant_ant_channel_period_set(FEC_CH, 8192u));
	zassert_ok(radiant_ant_channel_radio_freq_set(FEC_CH, RF_INDEX));
	zassert_ok(radiant_ant_channel_open(FEC_CH));
	api_housekeep_passes();
	w = armed_search_window();
	air_device(w, 0u, 0xCC00u, 0x11u, 1000u, &number);
	fake_radio_advance_to(w->t_open + 2000u);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(FEC_CH),
		      "setup: the FE-C channel did not acquire");
	return number;
}

/* Air an FE-C master in the armed sweep window on `ctrl`, at `sync`, or at
 * its t_open + 1 ms when `sync` is 0. Its device number takes the window's
 * first filter's low byte (the sweep rotates them; the channel's number is
 * a wildcard). Returns the sync time; the number goes to *number. */
static radiant_time_t air_in_sweep(uint8_t ctrl, radiant_time_t sync,
				   uint16_t *number)
{
	const struct fake_radio_arm *w = armed_search_window();
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t n;

	*number = (uint16_t)(0xCC00u | w->filters[0].addr[2]);
	n = fake_radio_build_ant_frame(frame, *number, 0x11u, 5u, peer_payload);
	if (sync == 0u) {
		sync = w->t_open + 1000u;
	}
	frame[6] = ctrl;
	zassert_ok(fake_radio_air_frame(sync, frame, n));
	/* Past the reply slot: the scheduler arms a transmit only just ahead
	 * of it, so a check any earlier would pass with no send coming. */
	fake_radio_advance_to(sync + RADIANT_TRANSFER_SLOT_REPLY_US + 100u);
	return sync;
}

/* The peer acknowledges the slave's transmit `tx`. */
static void ack_from_peer(uint16_t number, const struct fake_radio_arm *tx)
{
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t n = fake_radio_build_ant_frame(frame, number, 0x11u, 5u, peer_payload);

	frame[6] = RADIANT_CTRL_ACK_LAST_SEQ1;
	zassert_ok(fake_radio_air_frame(tx->t_sync_at + RADIANT_TRANSFER_REPLY_US,
				       frame, n));
	fake_radio_advance_past_close(tx->t_sync_at + RADIANT_TRANSFER_REPLY_US +
			      RADIANT_TRANSFER_ACK_GUARD_US + 999u);
	drain();
}

static void close_fec_ch(void)
{
	(void)radiant_ant_channel_close(FEC_CH);
	fake_radio_advance(1000u);
	drain();
}

/*
 * TODO item 3, second half. A command submitted while the channel searches
 * is held; the frame that reacquires the channel opens its slot, as a tracked
 * frame would. In the 2026-11-15 21:53 ride the master was heard 50 ms
 * before the deadline and the command still expired.
 */
ZTEST(api, test_fec_pending_sent_on_reacquiring_frame)
{
	uint16_t number;
	uint32_t sent;
	const struct fake_radio_arm *tx;
	radiant_time_t sync;

	api_long_match();

	(void)fec_acquire_beside_scan();
	sent = radiant_api_stats_get()->xfer_pending_reacquired;
	drop_to_search(FEC_CH);
	zassert_ok(radiant_ant_acknowledge_message_tx(FEC_CH, 8u, peer_payload),
		   "a command submitted while searching is held, not refused");
	zassert_false(radiant_sched_pending(FEC_CH),
		      "setup: the FE-C channel holds a slot, so it could be "
		      "the carrier");

	next_sweep_chunk();
	sync = air_in_sweep(RADIANT_CTRL_BROADCAST, 0u, &number);
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(FEC_CH),
		      "setup: the FE-C channel did not reacquire");
	tx = last_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);
	zassert_not_null(tx, "the reacquiring frame did not open the held "
			 "command's slot");
	zassert_equal(sync + RADIANT_TRANSFER_SLOT_REPLY_US, tx->t_sync_at);
	zassert_mem_equal(peer_payload, &tx->body[2], 8u);
	zassert_equal(sent + 1u, radiant_api_stats_get()->xfer_pending_reacquired);

	ack_from_peer(number, tx);
	zassert_equal(1u, count_channel_events(FEC_CH,
					       RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED));
	zassert_equal(0u, count_channel_events(FEC_CH,
					       RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	close_fec_ch();
	end_of_test();
	zassert_equal(0u, count_channel_events(FEC_CH,
					       RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
}

/*
 * The negatives: the frame the search hears does not send the held command,
 * whether it reacquires the channel (an opener) or not (a non-opener), and the
 * command still ends exactly once (here, at the close). `ctrl` is the frame's
 * control byte; `exact` whether the backend timestamps it.
 */
static void fec_reacquire_does_not_send(uint8_t ctrl, bool exact)
{
	uint16_t number;
	uint32_t sent;
	uint32_t arms;

	(void)fec_acquire_beside_scan();
	sent = radiant_api_stats_get()->xfer_pending_reacquired;
	drop_to_search(FEC_CH);
	zassert_ok(radiant_ant_acknowledge_message_tx(FEC_CH, 8u, peer_payload));
	arms = count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);
	next_sweep_chunk();
	fake_radio_caps_mut()->has_sync_timestamp = exact;
	(void)air_in_sweep(ctrl, 0u, &number);
	fake_radio_caps_mut()->has_sync_timestamp = true;
	drain();
	/* A non-opener does not reacquire at all (the slot-opener gate in
	 * radiant_search.c handle_ok()); an opener does. */
	zassert_equal(radiant_ctrl_is_slot_opener(ctrl)
			      ? RADIANT_CH_STATE_TRACKING
			      : RADIANT_CH_STATE_SEARCHING,
		      radiant_channel_state_get(FEC_CH),
		      "the FE-C channel's reacquisition on ctrl 0x%02x", ctrl);
	zassert_equal(arms, count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0),
		      "the held command was sent from a frame that cannot "
		      "open its slot");
	zassert_equal(sent, radiant_api_stats_get()->xfer_pending_reacquired);
	close_fec_ch();
	end_of_test();
	zassert_equal(1u, count_channel_events(FEC_CH,
					       RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	zassert_equal(0u, count_channel_events(FEC_CH,
					       RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED));
}

ZTEST(api, test_fec_pending_not_sent_on_reacquiring_acked_data)
{
	api_long_match();
	fec_reacquire_does_not_send(RADIANT_CTRL_ACK_DATA_OPEN, true);
}

ZTEST(api, test_fec_pending_not_sent_on_inexact_reacquiring_frame)
{
	api_long_match();
	fec_reacquire_does_not_send(RADIANT_CTRL_BROADCAST, false);
}

/* Another slave's 0x02 reply to the same master, heard by the continuous
 * search after it missed the master's frame, opens no reply slot. Since the
 * slot-opener gate it does not reacquire the channel either. */
ZTEST(api, test_fec_pending_not_sent_on_slave_broadcast_while_searching)
{
	api_long_match();
	fec_reacquire_does_not_send(RADIANT_CTRL_SLAVE_BROADCAST, true);
}

/* The same on a tracked window: a 0x02 does not send the pending command,
 * which then goes from the master's next frame. */
ZTEST(api, test_fec_pending_not_sent_on_tracked_slave_broadcast)
{
	uint16_t number;
	const struct fake_radio_arm *w;
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t n;
	radiant_time_t sync;
	uint32_t arms;

	api_long_match();
	number = fec_acquire(0u, true);

	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	arms = count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	sync = w->t_open + (w->t_close - w->t_open) / 2u;
	n = fake_radio_build_ant_frame(frame, number, 0x11u, 5u, peer_payload);
	frame[6] = RADIANT_CTRL_SLAVE_BROADCAST;
	zassert_ok(fake_radio_air_frame(sync, frame, n));
	fake_radio_advance_to(sync + RADIANT_TRANSFER_SLOT_REPLY_US + 1000u);
	drain();
	zassert_equal(arms, count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0),
		      "a slave's 0x02 opened the pending command's slot");
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));

	api_housekeep_passes();
	fec_exchange(number, RADIANT_CTRL_ACK_LAST_SEQ1, true);
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED));
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	end_of_test();
}

/*
 * The ride case: Zwift closes its scan channel once riding, so a dropped
 * FE-C channel is the only one searching and carries the sweep itself. The
 * reacquiring frame sends its held command (the bench on 2026-11-17 showed
 * every such command expiring while the carrier was skipped), the search's
 * hold on the slot is released with no done() lost, and the channel goes
 * on tracking: a second command completes on a tracked frame.
 */
ZTEST(api, test_fec_pending_on_the_lone_carrier_sent_on_reacquiring_frame)
{
	uint16_t number;
	uint32_t sent;
	const struct fake_radio_arm *tx;
	radiant_time_t sync;

	api_long_match();

	(void)fec_acquire(0u, true);
	sent = radiant_api_stats_get()->xfer_pending_reacquired;
	drop_to_search(CH);
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	sync = air_in_sweep(RADIANT_CTRL_BROADCAST, 0u, &number);
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "setup: the channel did not reacquire");
	tx = last_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);
	zassert_not_null(tx, "the lone carrier did not send from its "
			 "reacquiring frame");
	zassert_equal(sync + RADIANT_TRANSFER_SLOT_REPLY_US, tx->t_sync_at);
	zassert_equal(sent + 1u, radiant_api_stats_get()->xfer_pending_reacquired);
	ack_from_peer(number, tx);
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED));

	/* Tracking resumed: the next window is a tracked one, and a second
	 * command completes from it. */
	api_housekeep_passes();
	zassert_true(radiant_sched_pending(CH), "tracking was not resumed");
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	fec_exchange(number, RADIANT_CTRL_ACK_LAST_SEQ1, true);
	zassert_equal(2u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED));
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	end_of_test();
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
}

/*
 * A reacquiring frame delivered too late to arm its reply slot does not
 * send: under the MPSL gate a search frame reached the callback ~23 ms after
 * its sync and every such send expired in the scheduler (L15 bench
 * 2026-11-17). The command is kept, the carrier keeps its chunk, and the
 * next tracked frame sends it.
 */
ZTEST(api, test_fec_pending_not_sent_from_a_late_reacquiring_frame)
{
	uint16_t number;
	uint32_t sent;
	uint32_t arms;

	api_long_match();

	(void)fec_acquire(0u, true);
	sent = radiant_api_stats_get()->xfer_pending_reacquired;
	drop_to_search(CH);
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	arms = count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);
	fake_radio_set_rx_frame_delay_us(RADIANT_TRANSFER_SLOT_REPLY_US);
	(void)air_in_sweep(RADIANT_CTRL_BROADCAST, 0u, &number);
	fake_radio_advance(1000u); /* past the delayed delivery */
	fake_radio_restore_delays();
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "setup: the channel did not reacquire");
	zassert_equal(arms, count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0),
		      "a send was armed from a frame past its reply slot");
	zassert_equal(sent, radiant_api_stats_get()->xfer_pending_reacquired);
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "the held command was spent on a slot it could not make");

	/* The next tracked frame sends it. */
	api_housekeep_passes();
	{
		uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
		uint8_t n = fake_radio_build_ant_frame(frame, number, 0x11u, 5u,
						       peer_payload);
		radiant_time_t next = radiant_channel_next_slot(CH);
		const struct fake_radio_arm *tx;

		zassert_ok(fake_radio_air_frame(next, frame, n));
		fake_radio_advance_to(next + RADIANT_TRANSFER_SLOT_REPLY_US + 100u);
		tx = last_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);
		zassert_not_null(tx, "the next tracked frame did not send");
		zassert_equal(next + RADIANT_TRANSFER_SLOT_REPLY_US, tx->t_sync_at);
		ack_from_peer(number, tx);
	}
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED));
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	end_of_test();
}

/*
 * Actuator plan Phase 3R: the MPSL gate's leads. Placing a reservation
 * needs 3250 us of notice (PLACE_LEAD_US 3000 + HEAD_MARGIN_US), more than
 * the 2190 us reply offset, so under the ordinary rule a lever with BLE
 * never answered the first beacon it heard (bench 2026-12-15: 200 of 200 a
 * frame later). Programming inside a grant already held needs only the
 * nRF's arm lead.
 */
#define MPSL_PLACE_LEAD_US 3250u

static void arbitrated_caps(void)
{
	k_sched_lock();
	fake_radio_caps_mut()->min_arm_lead_us = MPSL_PLACE_LEAD_US;
	zassert_true(fake_radio_caps_mut()->min_arm_lead_in_grant_us <
			     RADIANT_TRANSFER_SLOT_REPLY_US,
		     "setup: the in-grant lead must fit the reply offset");
	k_sched_unlock();
}

/* A lever's press: the slave opened (here: dropped to search) with its
 * command held, and the first master frame heard. `held` is where the scan
 * chunk's grant ends, relative to the acquiring frame's sync, or 0 for no
 * grant. Returns the transmit armed at the reply slot, or NULL. */
static const struct fake_radio_arm *ri_first_beacon(int32_t held, uint16_t *number,
						     radiant_time_t *sync_out)
{
	const struct fake_radio_arm *w;
	radiant_time_t sync;

	(void)fec_acquire(0u, true);
	drop_to_search(CH);
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	arbitrated_caps();
	w = armed_search_window();
	sync = w->t_open + 1000u;
	fake_radio_set_held_until((held == 0) ? 0u : (radiant_time_t)((int64_t)sync + held));
	(void)air_in_sweep(RADIANT_CTRL_BROADCAST, sync, number);
	*sync_out = sync;
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "setup: the channel did not acquire");
	return last_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);
}

/* Where the whole exchange ends after the acquiring frame: the command at
 * the reply slot, then the acknowledgement window and its frame. */
static uint32_t ri_exchange_us(void)
{
	return RADIANT_TRANSFER_SLOT_REPLY_US + RADIANT_TRANSFER_REPLY_US +
	       RADIANT_TRANSFER_ACK_GUARD_US +
	       radiant_frame_tail_us(radiant_frame_format(RADIANT_FRAME_CFG_TRACKING)) +
	       radiant_radio_caps_get()->rx_close_hold_us;
}

/* The scan chunk's grant covers the exchange: the command goes in the first
 * beacon's reply slot, at the in-grant lead, and is acknowledged there. */
ZTEST(api, test_ri_command_sent_in_first_beacon_inside_held_grant)
{
	uint16_t number;
	uint32_t sent;
	uint32_t in_grant;
	radiant_time_t sync;
	const struct fake_radio_arm *tx;

	api_long_match();
	sent = radiant_api_stats_get()->xfer_pending_reacquired;
	in_grant = radiant_api_stats_get()->xfer_reply_in_grant;
	tx = ri_first_beacon(20000, &number, &sync);
	zassert_not_null(tx, "the first beacon's reply slot was not used inside "
			 "the held grant");
	zassert_equal(sync + RADIANT_TRANSFER_SLOT_REPLY_US, tx->t_sync_at);
	zassert_mem_equal(peer_payload, &tx->body[2], 8u);
	zassert_equal(sent + 1u, radiant_api_stats_get()->xfer_pending_reacquired);
	zassert_equal(in_grant + 1u, radiant_api_stats_get()->xfer_reply_in_grant);
	ack_from_peer(number, tx);
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED));
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	fake_radio_set_held_until(0u);
	end_of_test();
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
}

/* No grant held (or a backend that cannot say): the placement lead rules, the
 * acquiring frame does not send, and the command is kept, not spent. */
ZTEST(api, test_ri_command_kept_without_held_grant)
{
	uint16_t number;
	uint32_t sent;
	uint32_t in_grant;
	radiant_time_t sync;

	api_long_match();
	sent = radiant_api_stats_get()->xfer_pending_reacquired;
	in_grant = radiant_api_stats_get()->xfer_reply_in_grant;
	zassert_is_null(ri_first_beacon(0, &number, &sync),
			"a send was armed at the in-grant lead with no grant held");
	zassert_equal(sent, radiant_api_stats_get()->xfer_pending_reacquired);
	zassert_equal(in_grant, radiant_api_stats_get()->xfer_reply_in_grant);
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "the held command was spent");
	end_of_test();
}

/* A grant that ends inside the acknowledgement window would carry the command
 * and lose its acknowledgement, which spends the command (acknowledged data
 * is not retried): the first beacon is passed over. One microsecond more and
 * it is used. */
ZTEST(api, test_ri_command_kept_when_grant_ends_before_its_ack)
{
	uint16_t number;
	radiant_time_t sync;

	api_long_match();
	zassert_is_null(ri_first_beacon((int32_t)ri_exchange_us() - 1, &number, &sync),
			"a send was armed whose acknowledgement the grant cannot hold");
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	fake_radio_set_held_until(0u);
	end_of_test();

	api_long_match();
	zassert_not_null(ri_first_beacon((int32_t)ri_exchange_us(), &number, &sync),
			 "a grant holding the exact exchange was not used");
	fake_radio_set_held_until(0u);
	end_of_test();
}

/*
 * The scan chunk of a searching slave that can send carries the exchange's
 * follow-on reserve from its first post, before any command is held: that is
 * what keeps an elastic MPSL grant far enough ahead for the reply and its ACK
 * window, and a lever holds its command only after that chunk is placed (bench
 * 2026-12-15). A receive-only slave never sends and reserves nothing.
 */
ZTEST(api, test_ri_search_chunk_reserves_the_exchange)
{
	const uint16_t want = (uint16_t)(RADIANT_TRANSFER_SLOT_REPLY_US +
					 RADIANT_TRANSFER_REPLY_US +
					 RADIANT_TRANSFER_ACK_GUARD_US + 150u);

	api_long_match();
	(void)fec_acquire(0u, true);
	drop_to_search(CH);
	zassert_equal(want, armed_search_window()->follow_on_us,
		      "a search that may answer its first frame reserves no air");
	end_of_test();

	zassert_ok(radiant_ant_channel_unassign(CH));
	zassert_ok(radiant_ant_channel_assign(CH,
		(uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY, 0u, 0u));
	zassert_ok(radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_ok(radiant_ant_channel_open(CH));
	api_housekeep_passes();
	zassert_equal(0u, armed_search_window()->follow_on_us,
		      "a receive-only search reserved air");
	end_of_test();
}

/*
 * A carrier whose chunk still serves another searching channel keeps it:
 * the reacquiring frame does not send, and the next tracked frame, a period
 * later and inside the deadline, does.
 */
ZTEST(api, test_fec_pending_on_a_shared_carrier_waits_for_the_next_frame)
{
	uint16_t number;
	uint32_t sent;
	uint32_t arms;
	const struct fake_radio_arm *w;

	api_long_match();

	(void)fec_acquire(0u, true);
	/* A second slave that never finds its device keeps the sweep busy. */
	zassert_ok(radiant_ant_channel_assign(FEC_CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 0u, 0u));
	zassert_ok(radiant_ant_channel_id_set(FEC_CH, 0x7777u, 0x0Bu, 0u));
	zassert_ok(radiant_ant_channel_period_set(FEC_CH, 8070u));
	zassert_ok(radiant_ant_channel_radio_freq_set(FEC_CH, RF_INDEX));
	zassert_ok(radiant_ant_channel_open(FEC_CH));
	sent = radiant_api_stats_get()->xfer_pending_reacquired;
	drop_to_search(CH);
	next_sweep_chunk();
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	arms = count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);
	w = armed_search_window();
	(void)air_in_sweep(RADIANT_CTRL_BROADCAST, 0u, &number);
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "setup: the channel did not reacquire");
	zassert_equal(arms, count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0),
		      "a shared carrier sent from its reacquiring frame");
	zassert_equal(sent, radiant_api_stats_get()->xfer_pending_reacquired);

	/* The next tracked frame. The armed receive may be FEC_CH's chunk, so
	 * the master is aired at CH's projected slot, not fec_exchange()'s. */
	fake_radio_advance_past_close(w->t_close);
	drain();
	api_housekeep_passes();
	{
		uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
		uint8_t n = fake_radio_build_ant_frame(frame, number, 0x11u, 5u,
						       peer_payload);
		radiant_time_t next = radiant_channel_next_slot(CH);
		const struct fake_radio_arm *tx;

		zassert_ok(fake_radio_air_frame(next, frame, n));
		fake_radio_advance_to(next + RADIANT_TRANSFER_SLOT_REPLY_US + 100u);
		tx = last_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);
		zassert_not_null(tx, "the next tracked frame did not send");
		zassert_equal(next + RADIANT_TRANSFER_SLOT_REPLY_US, tx->t_sync_at);
		ack_from_peer(number, tx);
	}
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED));
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	close_fec_ch();
	end_of_test();
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
}

/*
 * A held command past its deadline is not sent by a late reacquiring frame:
 * the watchdog owns its failure. Virtual time is frozen across the sleeps,
 * so the last housekeeping before the frame runs before the deadline.
 */
ZTEST(api, test_fec_pending_not_sent_on_reacquiring_frame_past_deadline)
{
	uint16_t number;
	uint32_t arms;
	const struct fake_radio_arm *w;
	radiant_time_t deadline;
	radiant_time_t sync;

	api_long_match();

	(void)fec_acquire_beside_scan();
	drop_to_search(FEC_CH);
	zassert_ok(radiant_ant_acknowledge_message_tx(FEC_CH, 8u, peer_payload));
	deadline = radiant_radio_now() +
		   (radiant_time_t)RADIANT_API_ACK_OPENER_PERIODS *
			   radiant_channel_counts_to_us(8192u);
	arms = count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);
	/* Run the sweep's chunks until one spans the deadline. */
	for (;;) {
		api_housekeep_passes();
		w = armed_search_window();
		if (w->t_close > deadline + 3000u) {
			break;
		}
		fake_radio_advance_past_close(w->t_close);
		drain();
	}
	zassert_true(radiant_radio_now() < deadline, "setup: time passed the "
		     "deadline before the chunk that spans it");
	sync = deadline + 500u;
	if (sync < w->t_open + 1000u) {
		sync = w->t_open + 1000u;
	}
	(void)air_in_sweep(RADIANT_CTRL_BROADCAST, sync, &number);
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(FEC_CH),
		      "setup: the FE-C channel did not reacquire");
	zassert_equal(arms, count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0),
		      "a command past its deadline was sent");
	api_housekeep_passes();
	drain();
	zassert_equal(1u, count_channel_events(FEC_CH,
					       RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	close_fec_ch();
	end_of_test();
	zassert_equal(1u, count_channel_events(FEC_CH,
					       RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
}

ZTEST(api, test_fec_reacquisition_uses_new_peer_without_narrowing_wildcards)
{
	uint16_t first;

	api_long_match();
	first = fec_acquire(0u, true);
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	fec_exchange(first, RADIANT_CTRL_ACK_LAST_SEQ1, true);
	/* A real loss returns the still-open wildcard channel to SEARCHING. */
	(void)radiant_sched_cancel(CH);
	for (unsigned int i = 0u; i < RADIANT_CHANNEL_RX_FAIL_TO_SEARCH; i++) {
		(void)radiant_channel_on_slot_missed(CH, radiant_radio_now());
	}
	run_housekeeping();
	const struct fake_radio_arm *w = armed_search_window();
	uint16_t second;
	air_device(w, 0u, 0xDD00u, 0x11u, 1000u, &second);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_not_equal(first, second);
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));
	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	fec_exchange(second, RADIANT_CTRL_ACK_LAST_SEQ1, true);
	zassert_equal(2u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED));
	end_of_test();
}

ZTEST(api, test_fec_turnaround_survives_a_scan_terminal_delivered_after_its_airtime_tail)
{
	uint16_t number;
	radiant_time_t sync;
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;

	api_long_match();
	number = fec_acquire(0u, false);
	sync = radiant_channel_next_slot(CH);
	len = fake_radio_build_ant_frame(frame, number, 0x11u, 5u, peer_payload);

	/* Search tail = 112 us. Inject another 138 us of dispatch load: a
	 * four-channel hardware run still missed once with a 100 us budget.
	 * This changes callback delivery, not the accepted on-air window. */
	fake_radio_set_rx_terminal_delay_us(250u);
	zassert_ok(radiant_ant_channel_assign(1u, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 0u, 1u));
	zassert_ok(radiant_ant_channel_id_set(1u, 0u, 0u, 0u));
	zassert_ok(radiant_ant_channel_period_set(1u, 8192u));
	zassert_ok(radiant_ant_channel_radio_freq_set(1u, RF_INDEX));
	zassert_ok(radiant_ant_channel_open(1u));
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	zassert_ok(fake_radio_air_frame(sync, frame, len));
	frame[6] = RADIANT_CTRL_ACK_LAST_SEQ1;
	zassert_ok(fake_radio_air_frame(sync + RADIANT_TRANSFER_SLOT_REPLY_US +
				       RADIANT_TRANSFER_REPLY_US, frame, len));
	fake_radio_advance_past_close(sync + RADIANT_TRANSFER_SLOT_REPLY_US +
		RADIANT_TRANSFER_REPLY_US + RADIANT_TRANSFER_ACK_GUARD_US + 999u);
	drain();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED),
		      "a short gap scan consumed the transmit's arming lead");
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	zassert_ok(radiant_ant_channel_close(1u));
	end_of_test();
}

/* Log position of a channel event's first occurrence, or UINT32_MAX. */
static uint32_t first_channel_event_at(uint8_t ch, uint8_t code)
{
	for (uint32_t i = 0u; i < n_msg && i < MSGLOG_MAX; i++) {
		if (msglog[i].id == (uint8_t)RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
		    msglog[i].len >= 3u && msglog[i].data[0] == ch &&
		    msglog[i].data[1] == (uint8_t)RADIANT_WIRE_MESG_EVENT_ID &&
		    msglog[i].data[2] == code) {
			return i;
		}
	}
	return UINT32_MAX;
}

/*
 * A merged window does not stop on the first frame, so its terminal comes at
 * the union's close plus delivery delay. Handing the pending command off from
 * that terminal left 2190 - (close - sync) - delay for the arm: at the
 * nRF52840's 328 us lead, a frame early in a ~1.8 ms union never transmitted.
 */
ZTEST(api, test_fec_pending_command_survives_an_early_frame_in_a_merged_window)
{
	const radiant_time_t d = 1000u; /* second slave's slot after the first's */
	const struct fake_radio_arm *w = NULL;
	const struct fake_radio_arm *tx;
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t len;
	uint16_t number;
	uint16_t second;
	radiant_time_t s0;
	radiant_time_t sync;

	api_long_match();
	number = fec_acquire(0u, false);
	s0 = radiant_channel_next_slot(CH);

	fake_radio_caps_mut()->min_arm_lead_us = 328u;

	zassert_ok(radiant_ant_channel_assign(1u, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 0u, 0u));
	zassert_ok(radiant_ant_channel_id_set(1u, 0u, 0x11u, 0u));
	zassert_ok(radiant_ant_channel_period_set(1u, 8192u));
	zassert_ok(radiant_ant_channel_radio_freq_set(1u, RF_INDEX));
	zassert_ok(radiant_ant_channel_open(1u));

	/* Keep the first slave heard, then acquire the second d after it, in
	 * the scan chunk that fills the gap behind the first's window. */
	len = fake_radio_build_ant_frame(frame, number, 0x11u, 5u, peer_payload);
	zassert_ok(fake_radio_air_frame(s0, frame, len));
	fake_radio_advance_to(s0 + 600u);
	for (uint32_t n = fake_radio_arm_count(); n > 0u; n--) {
		const struct fake_radio_arm *a = fake_radio_arm(n - 1u);

		if (a != NULL && a->kind == FAKE_RADIO_ARM_RX &&
		    a->rc == RADIANT_RADIO_OK_RC && a->n_filters >= 2u &&
		    a->t_open <= s0 + d && a->t_close > s0 + d + 1000u) {
			w = a;
			break;
		}
	}
	zassert_not_null(w, "no scan chunk covered s0 + %u", (unsigned)d);
	air_device(w, 0u, 0xDD00u, 0x11u, (uint32_t)(s0 + d - w->t_open), &second);
	fake_radio_advance_to(s0 + d + 1000u);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(1u));

	s0 = radiant_channel_next_slot(CH);
	zassert_equal(s0 + d, radiant_channel_next_slot(1u));
	/* The acquiring scan chunk runs on to just before the first slave's next
	 * window; after it, let the pump post the second slave's window. Virtual
	 * time is frozen across the sleep, so nothing armed runs behind it. */
	fake_radio_advance_to(s0 - 1000u);
	api_housekeep_passes();
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(w);
	zassert_equal(2u, w->n_filters, "the two slaves' windows did not merge");
	zassert_true(w->t_close - w->t_open >= 1700u, "union only %u us",
		     (unsigned)(w->t_close - w->t_open));
	/* The terminal of a window that ran to its close, as delivered late. */
	fake_radio_set_rx_terminal_delay_us(250u);

	/* The first slave's master, 300 us early - inside its 400 us guard. */
	sync = s0 - 300u;
	zassert_ok(fake_radio_air_frame(sync, frame, len));
	frame[6] = RADIANT_CTRL_ACK_LAST_SEQ1;
	zassert_ok(fake_radio_air_frame(sync + RADIANT_TRANSFER_SLOT_REPLY_US +
				       RADIANT_TRANSFER_REPLY_US, frame, len));
	fake_radio_advance_to(sync + RADIANT_TRANSFER_SLOT_REPLY_US +
			      RADIANT_TRANSFER_REPLY_US + RADIANT_TRANSFER_ACK_GUARD_US +
			      1000u);
	drain();

	tx = last_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);
	zassert_not_null(tx, "the pending command never transmitted");
	zassert_equal(sync + RADIANT_TRANSFER_SLOT_REPLY_US, tx->t_sync_at);
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED));
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	zassert_ok(radiant_ant_channel_close(1u));
	end_of_test();
}

/*
 * At period 65535 the pending allowance is three periods, ~6 s; a 2.5 s search
 * timeout closes the channel first. The command must fail once, before the
 * close, and not be wiped silently by the unassign that CHANNEL_CLOSED invites.
 */
ZTEST(api, test_fec_pending_command_fails_when_search_timeout_closes_the_channel)
{
	const struct fake_radio_arm *w;
	uint32_t failed_at;
	uint32_t closed_at;

	zassert_ok(radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_ok(radiant_ant_channel_assign(CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 0u, 0u));
	zassert_ok(radiant_ant_channel_id_set(CH, 0xCC00u, 0x11u, 0u));
	zassert_ok(radiant_ant_channel_period_set(CH, 65535u));
	zassert_ok(radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_ok(radiant_ant_channel_search_timeout_set(CH, 1u)); /* 2.5 s */
	zassert_ok(radiant_ant_channel_open(CH));
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));

	/* Nobody answers: let the first window end, then refuse further arms
	 * so housekeeping can run with the radio idle. */
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(w);
	fake_radio_force_arm_repeat(RADIANT_RADIO_EBUSY, 1000u);
	fake_radio_advance_past_close(w->t_close);
	fake_radio_advance(3000000u);
	run_housekeeping();
	drain();

	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_RX_SEARCH_TIMEOUT));
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_CHANNEL_CLOSED));
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "the search timeout left the accepted command pending");
	failed_at = first_channel_event_at(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED);
	closed_at = first_channel_event_at(CH, RADIANT_WIRE_EVENT_CHANNEL_CLOSED);
	zassert_true(failed_at < closed_at,
		     "TX_FAILED (%u) arrived after CHANNEL_CLOSED (%u)",
		     (unsigned)failed_at, (unsigned)closed_at);

	zassert_ok(radiant_ant_channel_unassign(CH));
	fake_radio_advance(2000000u);
	run_housekeeping();
	drain();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	zassert_true(fake_radio_is_idle());

	api_assert_no_viol();
}

#if defined(CONFIG_RADIANT_SEC)
/* X_AUTH with unverified windows dropped: the strictest receive policy. */
static void fec_secure(uint16_t number)
{
	static const uint8_t root[16] = {
		0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
		0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
	};

	int rc[4];

	/* Under api_lock, as every real caller is (radiant_sec asserts it). */
	k_mutex_lock(&api_lock, K_FOREVER);
	rc[0] = radiant_sec_set_key(CH, root, 128, number);
	rc[1] = radiant_sec_set_devnum(CH, number);
	rc[2] = radiant_sec_configure(CH, RADIANT_SEC_SW_AUTH |
					      RADIANT_SEC_SW_DROP_UNVER, 2u,
				      RADIANT_SEC_PAGE_LO_DEFAULT,
				      RADIANT_SEC_PAGE_HI_DEFAULT);
	rc[3] = radiant_sec_set_epoch(CH, 1u, 0u, 8192u);
	k_mutex_unlock(&api_lock);
	for (int i = 0; i < 4; i++) {
		zassert_equal(RADIANT_SEC_OK, rc[i], "setup step %d", i);
	}
	zassert_true(radiant_sec_channel_is_secured(CH),
		     "setup: the channel did not arm");
}

/*
 * A CRC-valid secured-range page with a forged MAC is deferred by the policy
 * guard, and its verdict lags by a window. It must not open the slot of a
 * command queued before the channel was secured; the watchdog fails it.
 */
ZTEST(api, test_fec_unverified_frame_never_opens_a_pending_command_slot)
{
	static const uint8_t forged[8] = {
		0x05u, 0x01u, 0x5Au, 0xA5u, 0x00u, 0x11u, 0x22u, 0x33u
	};
	uint16_t number;
	uint32_t expired;
	const struct fake_radio_arm *w;
	uint8_t frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t n;
	radiant_time_t sync;

	api_long_match();
	number = fec_acquire(0u, false);
	expired = radiant_api_stats_get()->xfer_no_opener;
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	n = fake_radio_build_ant_frame(frame, number, 0x11u, 5u, forged);
	sync = w->t_open + (w->t_close - w->t_open) / 2u;

	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	fec_secure(number);
	zassert_ok(fake_radio_air_frame(sync, frame, n));
	fake_radio_advance_to(sync + RADIANT_TRANSFER_SLOT_REPLY_US +
			      RADIANT_TRANSFER_REPLY_US + 1000u);
	zassert_equal(0u, count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0),
		      "an unverified frame opened the pending command's slot");

	fake_radio_force_arm_repeat(RADIANT_RADIO_EBUSY, 100u);
	fake_radio_advance(600000u);
	run_housekeeping();
	drain();
	zassert_equal(expired + 1u, radiant_api_stats_get()->xfer_no_opener);
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));
	zassert_equal(0u, count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0));
	end_of_test();
}

/* Already secured at acceptance: the command takes the projected slot, as
 * before frame-driven handoff, and transmits with no frame received. */
ZTEST(api, test_fec_secured_channel_command_takes_the_projected_slot)
{
	uint16_t number;
	const struct fake_radio_arm *tx;
	radiant_time_t slot;

	api_long_match();
	number = fec_acquire(0u, false);

	fec_secure(number);
	slot = radiant_channel_next_slot(CH);
	zassert_not_equal(RADIANT_TIME_NEVER, slot);
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	fake_radio_advance_to(slot + RADIANT_TRANSFER_SLOT_REPLY_US + 1000u);
	tx = last_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);
	zassert_not_null(tx, "a secured channel's command waited for an opener");
	zassert_equal(slot + RADIANT_TRANSFER_SLOT_REPLY_US, tx->t_sync_at);
	end_of_test();
}
#endif

/* The radiant_ant_burst_tx() wrapper's own refusals; the engine behind it is
 * test_transfer.c's. It had no ztest caller at all, so removing the
 * advanced-burst gate or the NOT_OPENED mapping survived (review 2026-10-31,
 * E2-4). Today a SLAVE_RX_ONLY channel is not refused here, unlike
 * radiant_ant_acknowledge_message_tx() - that is a recorded decision, not pinned. */
ZTEST(api, test_burst_tx_refuses_what_it_cannot_send)
{
	uint8_t blk[24] = { 0x01u, 0x02u, 0x03u, 0x04u, 0x05u, 0x06u, 0x07u, 0x08u };
	const uint8_t seg = RADIANT_ANT_BURST_SEGMENT_START | RADIANT_ANT_BURST_SEGMENT_END;

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_CHANNEL_NOT_OPENED,
		      radiant_ant_burst_tx(CH, 8u, blk, seg), "a closed channel took a block");
	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	(void)run_one_quiet_period();
	(void)run_one_quiet_period();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE, radiant_ant_burst_tx(CH, 9u, blk, seg));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE, radiant_ant_burst_tx(CH, 8u, NULL, seg));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE, radiant_ant_burst_tx(CH, 16u, blk, seg),
		      "a 16-byte block was taken with advanced burst disabled");

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_burst_tx(CH, 8u, blk, seg));
	zassert_not_null(last_tx_with_ctrl(RADIANT_CTRL_ACK_DATA_OPEN),
			 "the one-packet burst was not armed");
	fake_radio_advance(PERIOD_US + RADIANT_TRANSFER_REPLY_US +
			   RADIANT_TRANSFER_ACK_GUARD_US + 1000u);
	drain();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "an unanswered burst must end in exactly one TX_FAILED");
	end_of_test();
}

/*
 * Rev 5.1 spec-gap fixes, 2026-11-11 (plan: fix/spec-rev51-gaps).
 */

/*
 * 1.4: a SLAVE_RX_ONLY channel (0x40) never transmits. An acknowledged packet
 * from the master is still handed to the host, but no acknowledgement is armed
 * - the master sees a missed ACK, as from a receiver out of range.
 */
ZTEST(api, test_an_rx_only_slave_delivers_acknowledged_data_but_never_transmits)
{
	uint16_t                     dev;
	const struct fake_radio_arm *w;
	uint8_t                      frame[AIR_LEN];
	radiant_time_t               t_data;
	uint32_t                     tx_before;

	api_long_match();

	open_and_acquire_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
				       &dev);
	run_housekeeping();
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(w, "setup: no tracked window was armed after acquiring");
	zassert_false(w->terminated, "setup: the tracked window had already ended");

	tx_before = fake_radio_stats()->arms_tx;
	t_data = w->t_open + ((w->t_close - w->t_open) / 2u);
	(void)build_peer_frame_for(frame, dev, RADIANT_CTRL_BURST_LAST_SEQ0,
				   peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(t_data, frame, AIR_LEN));
	fake_radio_advance_to(t_data + RADIANT_TRANSFER_REPLY_US + 1000u);
	drain();

	zassert_equal(1u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "the acknowledged packet was not delivered to the host");
	zassert_equal(tx_before, fake_radio_stats()->arms_tx,
		      "an RX-only slave armed %u transmit(s)",
		      (unsigned)(fake_radio_stats()->arms_tx - tx_before));

	end_of_test();
}

/* 1.4: and the host cannot make it transmit a burst, nor a TX-only master
 * take one it could never hear acknowledged. Same refusal as acknowledged
 * data. */
ZTEST(api, test_burst_tx_refuses_rx_only_and_tx_only_channels)
{
	uint8_t blk[8] = { 0x01u, 0x02u, 0x03u, 0x04u, 0x05u, 0x06u, 0x07u, 0x08u };
	const uint8_t seg = RADIANT_ANT_BURST_SEGMENT_START | RADIANT_ANT_BURST_SEGMENT_END;
	static const uint8_t types[2] = {
		(uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
		(uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER_TX_ONLY,
	};
	uint32_t i;

	for (i = 0u; i < 2u; i++) {
		open_channel(types[i]);
		zassert_equal((radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE,
			      radiant_ant_burst_tx(CH, 8u, blk, seg),
			      "channel type 0x%02x took a burst", types[i]);
		zassert_equal((radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE,
			      radiant_ant_acknowledge_message_tx(CH, 8u, blk));
		(void)radiant_ant_channel_close(CH);
		fake_radio_advance(PERIOD_US);
		drain();
		zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
			      radiant_ant_channel_unassign(CH));
	}

	end_of_test();
}

/*
 * 1.6: after an acknowledged message the master's next broadcast repeats
 * the packet it sent, not the host's stale broadcast buffer (Rev 5.1 p.109,
 * and docs/evidence/spike-b-results.md). A host broadcast write then wins again.
 * With CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT (owner ruling 75) the
 * next broadcast is the host's buffer instead.
 */
ZTEST(api, test_the_master_repeats_its_last_acknowledged_payload_until_the_host_writes)
{
	static const uint8_t ack_payload[8] = {
		0x33u, 0xA5u, 0x5Au, 0x01u, 0x02u, 0x03u, 0x04u, 0x05u
	};
	const struct fake_radio_arm *ack;
	const struct fake_radio_arm *next;
	radiant_time_t               t_tx;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	(void)run_one_quiet_period();
	t_tx = run_one_quiet_period();
	fake_radio_advance_to(t_tx + (PERIOD_US / 2u));
	drain();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_acknowledge_message_tx(CH, 8u, ack_payload));
	ack = last_tx_with_ctrl(RADIANT_CTRL_ACK_DATA_OPEN);
	zassert_not_null(ack, "no acknowledged-data packet was armed");

	/* Nothing answers: the transfer fails and the engine goes idle. A
	 * slot opener's window runs to the slave's slot-reply turnaround. */
	fake_radio_advance_past_close(ack->t_sync_at + RADIANT_TRANSFER_OPENER_REPLY_US +
			      RADIANT_TRANSFER_ACK_GUARD_US + 99u);
	drain();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED));

	/* The next slot, with no host write in between. */
	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	next = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
	zassert_not_null(next);
	zassert_true(next->t_sync_at > ack->t_sync_at,
		     "no broadcast slot was armed after the acknowledged one");
	if (IS_ENABLED(CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT)) {
		zassert_mem_equal(&next->body[BODY_D0], bcast_payload, 8u,
				  "the next broadcast repeated the acknowledged "
				  "payload, not the host's page");
	} else {
		zassert_mem_equal(&next->body[BODY_D0], ack_payload, 8u,
				  "the next broadcast did not repeat the "
				  "acknowledged payload");
	}

	/* The host writes: its page goes out from the next slot on. */
	fake_radio_advance_past_close(next->t_sync_at + RADIANT_TRANSFER_SLOT_REPLY_US +
			      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
	(void)run_one_quiet_period();
	next = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
	zassert_mem_equal(&next->body[BODY_D0], bcast_payload, 8u,
			  "a host broadcast write did not supersede the repeat");

	end_of_test();
}

/*
 * 1.6, the burst half: two one-packet blocks, the first acknowledged by the
 * slave, the second not. The next broadcast carries the SECOND packet - the
 * last one sent, acknowledged or not. With
 * CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT it carries the host's page
 * written before the burst, never the last packet (an Equipment Component's
 * tag), and the burst's own packets are unchanged.
 */
ZTEST(api, test_the_master_repeats_the_last_burst_packet_it_sent)
{
	uint8_t blk_a[8] = { 0xA0u, 0xA1u, 0xA2u, 0xA3u, 0xA4u, 0xA5u, 0xA6u, 0xA7u };
	uint8_t blk_b[8] = { 0xB0u, 0xB1u, 0xB2u, 0xB3u, 0xB4u, 0xB5u, 0xB6u, 0xB7u };
	uint8_t                      frame[AIR_LEN];
	const struct fake_radio_arm *p0;
	const struct fake_radio_arm *p1;
	const struct fake_radio_arm *next;
	radiant_time_t               t_tx;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	(void)run_one_quiet_period();
	t_tx = run_one_quiet_period();
	fake_radio_advance_to(t_tx + (PERIOD_US / 2u));
	drain();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_burst_tx(CH, 8u, blk_a, RADIANT_ANT_BURST_SEGMENT_START));
	p0 = last_tx_with_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0);
	zassert_not_null(p0, "burst packet 0 was not armed");

	/* The slave acknowledges packet 0 where a real one does: on its
	 * slot-reply turnaround, +2209 us for a Garmin USB-m (2026-11-11),
	 * not the +1560 a burst receiver uses. */
	(void)build_peer_frame(frame,
			       radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0),
			       peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(p0->t_sync_at + 2209u,
					   frame, AIR_LEN));
	fake_radio_advance_to(p0->t_sync_at + 2209u + 200u);
	drain();
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "a slot-opening packet's acknowledgement at +2209 us was "
		      "not heard");

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_burst_tx(CH, 8u, blk_b, RADIANT_ANT_BURST_SEGMENT_END),
		      "the second block was refused");
	p1 = last_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ1);
	zassert_not_null(p1, "burst packet 1 was not armed");

	/* Nobody acknowledges packet 1 (and, with no retries for the final
	 * packet once they exhaust, the transfer fails). */
	fake_radio_advance(PERIOD_US);
	drain();
	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	next = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
	zassert_not_null(next);
	zassert_true(next->t_sync_at > p1->t_sync_at,
		     "no broadcast slot was armed after the burst");
	if (IS_ENABLED(CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT)) {
		zassert_mem_equal(&next->body[BODY_D0], bcast_payload, 8u,
				  "the next broadcast was not the host's page "
				  "written before the burst");
		zassert_mem_equal(&p0->body[BODY_D0], blk_a, 8u,
				  "the burst's first packet changed");
		zassert_mem_equal(&p1->body[BODY_D0], blk_b, 8u,
				  "the burst's last packet changed");
	} else {
		zassert_mem_equal(&next->body[BODY_D0], blk_b, 8u,
				  "the next broadcast did not repeat the last "
				  "burst packet");
	}
	/* And on the master's own grid: packet 0 was the slot, packet 1 and
	 * its retries were not. Re-anchoring on them walked the grid by the
	 * burst's length and a real slave lost the master (2026-11-11). */
	zassert_equal(0u, (uint32_t)((next->t_sync_at - p0->t_sync_at) %
				     PERIOD_US),
		      "the burst moved the master's slot grid by %u us",
		      (unsigned)((next->t_sync_at - p0->t_sync_at) % PERIOD_US));

	fake_radio_advance_past_close(next->t_sync_at + RADIANT_TRANSFER_SLOT_REPLY_US +
			      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
	end_of_test();
}

/*
 * The transmit that ran at t: armed, terminated OK. A slot a host write
 * replaced leaves its first arm in the log, aborted, so the last arm with a
 * control byte is not enough to say what went on the air.
 */
static const struct fake_radio_arm *tx_sent_at(radiant_time_t t)
{
	uint32_t n = fake_radio_arm_count();

	while (n > 0u) {
		const struct fake_radio_arm *a = fake_radio_arm(--n);

		if (a != NULL && a->kind == FAKE_RADIO_ARM_TX &&
		    a->rc == RADIANT_RADIO_OK_RC && a->t_sync_at == t &&
		    a->terminated &&
		    a->terminal_status == RADIANT_RADIO_STATUS_OK) {
			return a;
		}
	}
	return NULL;
}

/*
 * Run a two-packet burst whose second packet nobody acknowledges, to the
 * first broadcast slot the core books after it. Returns that slot, armed
 * and not yet run, and the burst's two packets in *p0_out / *p1_out.
 */
static const struct fake_radio_arm *
run_burst_to_booked_slot(const uint8_t *blk_a, const uint8_t *blk_b,
			 const struct fake_radio_arm **p0_out,
			 const struct fake_radio_arm **p1_out)
{
	uint8_t                      a[8];
	uint8_t                      b[8];
	uint8_t                      frame[AIR_LEN];
	const struct fake_radio_arm *p0;
	const struct fake_radio_arm *p1;
	const struct fake_radio_arm *next;
	radiant_time_t               t_tx;

	memcpy(a, blk_a, sizeof(a));
	memcpy(b, blk_b, sizeof(b));
	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	(void)run_one_quiet_period();
	t_tx = run_one_quiet_period();
	fake_radio_advance_to(t_tx + (PERIOD_US / 2u));
	drain();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_burst_tx(CH, 8u, a, RADIANT_ANT_BURST_SEGMENT_START));
	p0 = last_tx_with_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0);
	zassert_not_null(p0, "burst packet 0 was not armed");
	(void)build_peer_frame(frame,
			       radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0),
			       peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(p0->t_sync_at + 2209u, frame, AIR_LEN));
	fake_radio_advance_to(p0->t_sync_at + 2209u + 200u);
	drain();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_burst_tx(CH, 8u, b, RADIANT_ANT_BURST_SEGMENT_END));
	p1 = last_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ1);
	zassert_not_null(p1, "burst packet 1 was not armed");

	/* Until the transfer ends (packet 1 unacknowledged, its retries
	 * spent) and the slot after it is booked, and no further. */
	for (int i = 0; i < 2000; i++) {
		next = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
		if (next != NULL && next->t_sync_at > p1->t_sync_at &&
		    !next->terminated) {
			break;
		}
		next = NULL;
		fake_radio_advance(1000u);
		drain();
		if (fake_radio_is_idle()) {
			run_housekeeping();
		}
	}
	zassert_not_null(next, "no broadcast slot was booked after the burst");
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED) +
			  count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED),
		      "the burst did not end once");
	*p0_out = p0;
	*p1_out = p1;
	return next;
}

/*
 * Owner ruling 75. The host answers a burst's end at once, while the slot
 * after it is already booked. Without CONFIG_RADIANT_MASTER_BROADCAST_
 * REPLACES_REPEAT (every image but the Equipment Component) that slot still
 * repeats the burst's last packet (Rev 5.1 p.109) and the host's page goes
 * in the slot after. With it, the host's page goes in the booked slot.
 */
ZTEST(api, test_a_host_write_after_a_burst_and_the_booked_slot)
{
	static const uint8_t blk_a[8] = { 0x21u, 0xA1u, 0xA2u, 0xA3u, 0xA4u, 0xA5u, 0xA6u, 0xA7u };
	/* A tag that starts like page 1. */
	static const uint8_t blk_b[8] = { 0x01u, 0xB1u, 0xB2u, 0xB3u, 0xB4u, 0xB5u, 0xB6u, 0xB7u };
	static const uint8_t fresh[8] = { 0x01u, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu };
	const struct fake_radio_arm *p0;
	const struct fake_radio_arm *p1;
	const struct fake_radio_arm *booked;
	const struct fake_radio_arm *sent;
	radiant_time_t               t_slot;
	uint8_t                      buf[8];

	booked = run_burst_to_booked_slot(blk_a, blk_b, &p0, &p1);
	t_slot = booked->t_sync_at;
	zassert_true(t_slot > radiant_radio_now() + 10000u,
		     "the booked slot is only %u us away",
		     (unsigned)(t_slot - radiant_radio_now()));
	zassert_mem_equal(&p0->body[BODY_D0], blk_a, 8u, "packet 0 changed");
	zassert_mem_equal(&p1->body[BODY_D0], blk_b, 8u, "packet 1 changed");

	memcpy(buf, fresh, sizeof(buf));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_broadcast_message_tx(CH, 8u, buf));
	drain();

	fake_radio_advance_past_tx(t_slot);
	sent = tx_sent_at(t_slot);
	zassert_not_null(sent, "nothing went out in the booked slot");
	zassert_equal(RADIANT_CTRL_BROADCAST, sent->body[BODY_CTRL]);
	if (IS_ENABLED(CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT)) {
		zassert_mem_equal(&sent->body[BODY_D0], fresh, 8u,
				  "the booked slot did not carry the host's write");
	} else {
		zassert_mem_equal(&sent->body[BODY_D0], blk_b, 8u,
				  "the booked slot did not repeat the last burst "
				  "packet (Rev 5.1 p.109)");
	}

	/* The slot after carries the host's page either way. */
	fake_radio_advance_past_close(t_slot + RADIANT_TRANSFER_SLOT_REPLY_US +
				      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
	drain();
	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	sent = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
	zassert_not_null(sent);
	zassert_equal(t_slot + PERIOD_US, sent->t_sync_at,
		      "the slot after was not one period on");
	zassert_mem_equal(&sent->body[BODY_D0], fresh, 8u,
			  "the slot after did not carry the host's write");

	end_of_test();
}

/*
 * Ruling 75's bound: a write that lands with the booked slot under
 * API_BCAST_REPLACE_MARGIN_US (3 ms) plus the arm lead away leaves it as
 * booked - the host's page written before the burst, not the tag - and
 * goes out in the slot after.
 */
ZTEST(api, test_a_late_host_write_leaves_the_booked_slot_after_a_burst)
{
	static const uint8_t blk_a[8] = { 0x21u, 0xA1u, 0xA2u, 0xA3u, 0xA4u, 0xA5u, 0xA6u, 0xA7u };
	static const uint8_t blk_b[8] = { 0x30u, 0xB1u, 0xB2u, 0xB3u, 0xB4u, 0xB5u, 0xB6u, 0xB7u };
	static const uint8_t fresh[8] = { 0x01u, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu };
	const struct fake_radio_arm *p0;
	const struct fake_radio_arm *p1;
	const struct fake_radio_arm *booked;
	const struct fake_radio_arm *sent;
	radiant_time_t               t_slot;
	uint32_t                     arms;
	uint8_t                      buf[8];

	Z_TEST_SKIP_IFNDEF(CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT);

	booked = run_burst_to_booked_slot(blk_a, blk_b, &p0, &p1);
	t_slot = booked->t_sync_at;
	fake_radio_advance_to(t_slot - 1500u);
	drain();
	zassert_false(booked->terminated, "the booked slot already ran");

	arms = fake_radio_arm_count();
	memcpy(buf, fresh, sizeof(buf));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_broadcast_message_tx(CH, 8u, buf));
	zassert_equal(arms, fake_radio_arm_count(),
		      "a write 1.5 ms before the slot re-armed it");

	fake_radio_advance_past_tx(t_slot);
	sent = tx_sent_at(t_slot);
	zassert_not_null(sent, "nothing went out in the booked slot");
	zassert_mem_equal(&sent->body[BODY_D0], bcast_payload, 8u,
			  "the booked slot was not the host's page from before "
			  "the burst");

	fake_radio_advance_past_close(t_slot + RADIANT_TRANSFER_SLOT_REPLY_US +
				      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
	drain();
	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	sent = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
	zassert_not_null(sent);
	zassert_equal(t_slot + PERIOD_US, sent->t_sync_at);
	zassert_mem_equal(&sent->body[BODY_D0], fresh, 8u,
			  "the slot after did not carry the host's write");

	end_of_test();
}

/*
 * The replacement is for the slot after a transfer only: an ordinary write
 * with a slot booked keeps its timing (the booked slot sends what it was
 * booked with), with the option or without. CONFIG_RADIANT_MASTER_LATE_WRITE
 * is the option for an ordinary write: then the booked slot carries it, unless
 * it comes too close to the slot.
 */
ZTEST(api, test_an_ordinary_host_write_does_not_rebook_the_slot)
{
	static const uint8_t fresh[8] = { 0x01u, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu };
	const struct fake_radio_arm *booked;
	const struct fake_radio_arm *sent;
	radiant_time_t               t_tx;
	uint32_t                     arms;
	uint8_t                      buf[8];

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	(void)run_one_quiet_period();
	t_tx = run_one_quiet_period();
	fake_radio_advance_to(t_tx + (PERIOD_US / 2u));
	drain();
	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	booked = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
	zassert_not_null(booked);
	zassert_false(booked->terminated, "no slot is booked");

	t_tx = booked->t_sync_at;
	arms = fake_radio_arm_count();
	memcpy(buf, fresh, sizeof(buf));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_broadcast_message_tx(CH, 8u, buf));
	if (!IS_ENABLED(CONFIG_RADIANT_MASTER_LATE_WRITE)) {
		zassert_equal(arms, fake_radio_arm_count(),
			      "an ordinary write re-armed the booked slot");
	} else {
		/* And one 1.5 ms before the slot leaves it as it is. */
		fake_radio_advance_to(t_tx - 1500u);
		drain();
		arms = fake_radio_arm_count();
		buf[7] ^= 0xFFu;
		zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
			      radiant_ant_broadcast_message_tx(CH, 8u, buf));
		zassert_equal(arms, fake_radio_arm_count(), "re-armed 1.5 ms before the slot");
	}

	fake_radio_advance_past_tx(t_tx);
	sent = tx_sent_at(t_tx);
	zassert_not_null(sent);
	zassert_mem_equal(&sent->body[BODY_D0],
			  IS_ENABLED(CONFIG_RADIANT_MASTER_LATE_WRITE) ? fresh : bcast_payload, 8u,
			  "the booked slot carries the wrong write");

	fake_radio_advance_past_close(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
				      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
	end_of_test();
}

#if defined(CONFIG_RADIANT_MASTER_LATE_WRITE)
/* A master with its host's page from before booked in the slot at the instant
 * returned, half a period away. */
static radiant_time_t late_write_booked(void)
{
	const struct fake_radio_arm *booked;
	radiant_time_t               t_tx;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	(void)run_one_quiet_period();
	t_tx = run_one_quiet_period();
	fake_radio_advance_to(t_tx + (PERIOD_US / 2u));
	drain();
	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	booked = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
	zassert_not_null(booked);
	zassert_false(booked->terminated, "no slot is booked");
	return booked->t_sync_at;
}

/*
 * The limit of CONFIG_RADIANT_MASTER_LATE_WRITE: a write replaces the booked
 * page up to API_BCAST_REPLACE_MARGIN_US and the arm lead before the slot. One
 * microsecond either side of it, and as late as a write can come: every slot
 * sends one frame, with one whole page, and gives one EVENT_TX.
 */
ZTEST(api, test_a_late_write_at_its_limit)
{
	static const uint8_t fresh[8] = { 0x01u, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu };
	const uint32_t limit = 3000u + radiant_radio_caps_get()->min_arm_lead_us;
	const uint32_t before[] = { limit + 1u, limit, 1u };

	for (uint32_t i = 0u; i < ARRAY_SIZE(before); i++) {
		const radiant_time_t         t = late_write_booked();
		const struct fake_radio_arm *sent;
		uint32_t                     tx_events;
		uint8_t                      buf[8];

		fake_radio_advance_to(t - before[i]);
		drain();
		tx_events = count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_TX);
		memcpy(buf, fresh, sizeof(buf));
		zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
			      radiant_ant_broadcast_message_tx(CH, 8u, buf));
		for (uint32_t n = 0u; n < 2u; n++) {
			const radiant_time_t t_n = t + (radiant_time_t)n * PERIOD_US;
			const bool           is_new = n > 0u || before[i] > limit;
			uint32_t             frames = 0u;

			fake_radio_advance_past_close(t_n + RADIANT_TRANSFER_SLOT_REPLY_US +
						      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
			drain();
			if (fake_radio_is_idle()) {
				run_housekeeping();
			}
			sent = tx_sent_at(t_n);
			zassert_not_null(sent, "%u us: slot %u sent nothing", before[i], n);
			zassert_mem_equal(&sent->body[BODY_D0], is_new ? fresh : bcast_payload, 8u,
					  "%u us: slot %u", before[i], n);
			for (uint32_t k = 0u; k < fake_radio_arm_count(); k++) {
				const struct fake_radio_arm *a = fake_radio_arm(k);

				if (a != NULL && a->kind == FAKE_RADIO_ARM_TX &&
				    a->rc == RADIANT_RADIO_OK_RC && a->t_sync_at == t_n &&
				    a->terminated &&
				    a->terminal_status == RADIANT_RADIO_STATUS_OK) {
					frames++;
				}
			}
			zassert_equal(1u, frames, "%u us: slot %u", before[i], n);
			zassert_equal(tx_events + n + 1u,
				      count_channel_events(CH, (uint8_t)RADIANT_WIRE_EVENT_TX),
				      "%u us: slot %u", before[i], n);
		}
		end_of_test();
		api_reset(true);
	}
}

/*
 * An acknowledged page written late has the booked slot already, with the
 * option or without. A broadcast written on top of it is refused, so it does
 * not take that slot.
 */
ZTEST(api, test_a_late_write_leaves_an_acknowledged_page)
{
	static const uint8_t ack[8] = { 0x22u, 1u, 2u, 3u, 4u, 5u, 6u, 7u };
	static const uint8_t fresh[8] = { 0x01u, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu, 0x5Eu };
	const radiant_time_t         t = late_write_booked();
	const struct fake_radio_arm *sent;
	uint8_t                      buf[8];

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_acknowledge_message_tx(CH, 8u, ack));
	memcpy(buf, fresh, sizeof(buf));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_TRANSFER_IN_PROGRESS,
		      radiant_ant_broadcast_message_tx(CH, 8u, buf));
	fake_radio_advance_past_tx(t);
	sent = tx_sent_at(t);
	zassert_not_null(sent);
	zassert_not_equal(RADIANT_CTRL_BROADCAST, sent->body[BODY_CTRL]);
	zassert_mem_equal(&sent->body[BODY_D0], ack, 8u, "the acknowledged page was replaced");
	end_of_test();
}
#endif

/* 1.7: the capabilities form of 0x78 advertises no frequency hopping,
 * because nothing in RadiANT hops. */
ZTEST(api, test_advanced_burst_capabilities_advertise_8_bytes_and_no_frequency_hopping)
{
	uint8_t cfg[RADIANT_WIRE_MESG_CONFIG_ADV_BURST_REQ_CAPABILITIES_SIZE];

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_adv_burst_config_get(0u, cfg));
	/* radiant_burst sends 8-byte packets on air; the advertised maximum must match. */
	zassert_equal((uint8_t)RADIANT_WIRE_ADV_BURST_MODES_SIZE_8_BYTES, cfg[0],
		      "advertised packet size code is 0x%02x", cfg[0]);
	zassert_equal(0u, cfg[1] & (uint8_t)RADIANT_WIRE_ADV_BURST_MODES_FREQ_HOP,
		      "frequency hopping is advertised (modes 0x%02x)", cfg[1]);

	api_assert_no_viol();
}

/*
 * With advanced burst enabled, host blocks of 16 and 24 bytes are accepted and
 * fragmented into 8-byte packets on air (the capabilities form advertises
 * 8 bytes, so the radio sends what it reports). Before enabling, the same
 * sizes are refused (test_burst_tx_refuses_what_it_cannot_send).
 */
/*
 * A multi-packet burst may retry before it gives up, so wait period by period
 * (bounded) until the channel has reported `want` TX_FAILED events, then run
 * a few more periods to catch a duplicate.
 */
static void wait_for_tx_failed(uint32_t want)
{
	for (int i = 0; i < 64 &&
	     count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED) < want; i++) {
		fake_radio_advance(PERIOD_US);
		drain();
	}
	for (int i = 0; i < 8; i++) {
		fake_radio_advance(PERIOD_US);
		drain();
	}
}

ZTEST(api, test_advanced_burst_accepts_16_and_24_byte_blocks_once_enabled)
{
	/* [enable, size code 0x03 (24 bytes), required, 0, 0, optional, 0, 0]:
	 * the layout ant_features.py configures, without its filler byte. */
	static const uint8_t enable_24[8] = { 0x01u, 0x03u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };
	uint8_t blk[24] = { 0x01u, 0x02u, 0x03u, 0x04u, 0x05u, 0x06u, 0x07u, 0x08u };
	const uint8_t seg = RADIANT_ANT_BURST_SEGMENT_START | RADIANT_ANT_BURST_SEGMENT_END;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	(void)run_one_quiet_period();
	(void)run_one_quiet_period();

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_adv_burst_config_set(enable_24, (uint8_t)sizeof(enable_24)),
		      "advanced burst would not enable");

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_burst_tx(CH, 16u, blk, seg),
		      "a 16-byte block was refused with advanced burst enabled");
	wait_for_tx_failed(1u);
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "the unanswered 16-byte burst did not end in exactly one TX_FAILED");

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_burst_tx(CH, 24u, blk, seg),
		      "a 24-byte block was refused with advanced burst enabled");
	wait_for_tx_failed(2u);
	zassert_equal(2u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED),
		      "the unanswered 24-byte burst did not end in its own TX_FAILED");
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED),
		      "an unanswered burst reported completion");

	/* Sizes outside 8/16/24 stay refused whether or not burst is enabled. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE,
		      radiant_ant_burst_tx(CH, 9u, blk, seg));

	end_of_test();
}

/*
 * Phase 3: a SLAVE's broadcast goes back to its master. Captured 2026-11-11
 * from a Garmin USB-m slave (archive/captures/radio/
 * 2026-11-11-slave-broadcast-garmin.log): control byte 0x02, +2176..+2215 us
 * after the master's frame, each host write once. Before, the write returned
 * success and nothing was ever transmitted.
 */
ZTEST(api, test_a_slave_broadcast_goes_out_once_in_the_masters_reply_window)
{
	static const uint8_t page[8] = {
		0x5Bu, 0x00u, 0xA5u, 0x5Au, 0x01u, 0x02u, 0x03u, 0x04u
	};
	uint8_t                      buf[8];
	uint16_t                     dev;
	const struct fake_radio_arm *w;
	const struct fake_radio_arm *tx;
	radiant_time_t               t_master;
	uint8_t                      pending = 0xFFu;

	api_long_match();

	open_and_acquire_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE, &dev);
	run_housekeeping();

	memcpy(buf, page, sizeof(buf));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_broadcast_message_tx(CH, 8u, buf));
	drain();
	n_msg = 0u;

	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(w, "no tracked window armed");
	zassert_false(w->terminated);
	t_master = w->t_open + ((w->t_close - w->t_open) / 2u);
	air_tracked_frame(w, dev);
	fake_radio_advance_to(t_master + RADIANT_TRANSFER_SLOT_REPLY_US + 1000u);
	drain();

	tx = last_tx_with_ctrl(RADIANT_CTRL_SLAVE_BROADCAST);
	zassert_not_null(tx, "the slave never transmitted its broadcast");
	zassert_equal(t_master + RADIANT_TRANSFER_SLOT_REPLY_US, tx->t_sync_at,
		      "the slave broadcast must sit in the master's reply window");
	zassert_mem_equal(&tx->body[BODY_D0], page, 8u);
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TX),
		      "a slave broadcast must raise exactly one EVENT_TX");
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_pending_transmit_get(CH, &pending));
	zassert_equal(0u, pending, "the write is still pending after it went out");

	/* The slot clock is the master's frame, not our transmit: the next
	 * tracked window is centred one period after the master. */
	zassert_equal(t_master + PERIOD_US, radiant_channel_next_slot(CH),
		      "the slave's own transmit moved its slot clock");

	/* And once only: the next master frame carries no second 0x02. */
	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(w);
	air_tracked_frame(w, dev);
	fake_radio_advance_to(w->t_close + RADIANT_TRANSFER_SLOT_REPLY_US + 1000u);
	drain();
	zassert_equal(1u, count_tx_with_ctrl(RADIANT_CTRL_SLAVE_BROADCAST),
		      "one host write went out more than once");
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TX));

	end_of_test();
}

/*
 * Review 2026-11-09: a write that lands between the reply's snapshot and its
 * completion. The completion used to clear bcast_pending whatever had been
 * written since, so the second write was silently dropped: never sent, and
 * radiant_ant_pending_transmit_get() said nothing was waiting.
 */
ZTEST(api, test_a_slave_broadcast_written_mid_reply_still_goes_out)
{
	static const uint8_t page_a[8] = {
		0x5Bu, 0x00u, 0xA5u, 0x5Au, 0x01u, 0x02u, 0x03u, 0x04u
	};
	static const uint8_t page_b[8] = {
		0x5Bu, 0x01u, 0xB6u, 0x6Bu, 0x05u, 0x06u, 0x07u, 0x08u
	};
	uint8_t                      buf[8];
	uint16_t                     dev;
	const struct fake_radio_arm *w;
	const struct fake_radio_arm *tx;
	radiant_time_t               t_master;
	uint8_t                      pending = 0xFFu;

	api_long_match();

	open_and_acquire_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE, &dev);
	run_housekeeping();

	memcpy(buf, page_a, sizeof(buf));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_broadcast_message_tx(CH, 8u, buf));
	drain();
	n_msg = 0u;

	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(w, "no tracked window armed");
	zassert_false(w->terminated);
	t_master = w->t_open + ((w->t_close - w->t_open) / 2u);
	air_tracked_frame(w, dev);

	/* The master's frame is received and the reply posted with A, but the
	 * reply has not gone out yet. */
	fake_radio_advance_to(t_master + 1000u);
	drain();
	tx = last_tx_with_ctrl(RADIANT_CTRL_SLAVE_BROADCAST);
	zassert_not_null(tx, "setup: the reply was not posted on reception");
	zassert_false(tx->terminated, "setup: the reply already went out");
	zassert_true(t_master + 1000u < tx->t_sync_at,
		     "setup: the reply is not still ahead");

	/* B, in that gap. */
	memcpy(buf, page_b, sizeof(buf));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_broadcast_message_tx(CH, 8u, buf));
	drain();

	fake_radio_advance_to(t_master + RADIANT_TRANSFER_SLOT_REPLY_US + 1000u);
	drain();
	tx = last_tx_with_ctrl(RADIANT_CTRL_SLAVE_BROADCAST);
	zassert_not_null(tx);
	zassert_mem_equal(&tx->body[BODY_D0], page_a, 8u,
			  "the reply in flight did not carry A");
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_pending_transmit_get(CH, &pending));
	zassert_equal(1u, pending,
		      "B was cleared by A's completion: it will never go out");

	/* The next master frame carries B. */
	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(w);
	air_tracked_frame(w, dev);
	fake_radio_advance_to(w->t_close + RADIANT_TRANSFER_SLOT_REPLY_US + 1000u);
	drain();
	zassert_equal(2u, count_tx_with_ctrl(RADIANT_CTRL_SLAVE_BROADCAST),
		      "B never went out");
	tx = last_tx_with_ctrl(RADIANT_CTRL_SLAVE_BROADCAST);
	zassert_mem_equal(&tx->body[BODY_D0], page_b, 8u,
			  "the second reply did not carry B");
	zassert_equal(2u, count_channel_events(CH, RADIANT_WIRE_EVENT_TX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_pending_transmit_get(CH, &pending));
	zassert_equal(0u, pending, "B is still pending after it went out");

	end_of_test();
}

/* An RX-only slave never transmits its broadcast buffer. */
ZTEST(api, test_an_rx_only_slave_never_transmits_a_broadcast)
{
	uint8_t                      buf[8] = { 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u };
	uint16_t                     dev;
	const struct fake_radio_arm *w;

	api_long_match();

	open_and_acquire_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
				       &dev);
	run_housekeeping();
	(void)radiant_ant_broadcast_message_tx(CH, 8u, buf);
	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(w);
	air_tracked_frame(w, dev);
	fake_radio_advance_to(w->t_close + RADIANT_TRANSFER_SLOT_REPLY_US + 1000u);
	drain();
	zassert_equal(0u, fake_radio_stats()->arms_tx,
		      "an RX-only slave transmitted");

	end_of_test();
}

/* ---------------------------------------------------------------------------
 * MESG_RADIANT_DIAG (0xF7, ADR 0023). Run by the radiant.api.diag scenario.
 * ---------------------------------------------------------------------------
 */
#if defined(CONFIG_RADIANT_DIAG_COUNTERS)
#include <zephyr/sys/byteorder.h>

static uint32_t diag_u32(const uint8_t *page, unsigned int field)
{
	return sys_get_le32(&page[4u + 4u * field]);
}

ZTEST(api, test_diag_every_page_has_the_fixed_shape)
{
	uint8_t out[RADIANT_DIAG_BODY_LEN];

	for (uint8_t p = 0; p < RADIANT_DIAG_PAGES; p++) {
		memset(out, 0xEE, sizeof(out));
		zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
			      radiant_ant_diag_page(p, out), "page %u refused", p);
		zassert_equal(p, out[0], "page byte");
		zassert_equal(RADIANT_DIAG_VERSION, out[1], "version byte");
		zassert_equal(RADIANT_DIAG_BACKEND_FAKE, out[3],
			      "page %u names backend 0x%02x", p, out[3]);
	}
	/* The fake measures nothing on the backend pages, and says so with
	 * 0xFFFFFFFF and the flag - never with a zero. */
	zassert_ok(radiant_ant_diag_page(RADIANT_DIAG_PAGE_BACKEND_A, out));
	zassert_equal(RADIANT_DIAG_FLAG_UNMEASURED,
		      out[2] & RADIANT_DIAG_FLAG_UNMEASURED);
	for (unsigned int f = 0; f < RADIANT_DIAG_FIELDS; f++) {
		zassert_equal(RADIANT_DIAG_NOT_MEASURED, diag_u32(out, f),
			      "backend field %u", f);
	}
	/* A build without the coverage counter says so too. */
	zassert_ok(radiant_ant_diag_page(RADIANT_DIAG_PAGE_SEARCH_B, out));
	zassert_equal(IS_ENABLED(CONFIG_RADIANT_SEARCH_COVERAGE)
			      ? 0u : RADIANT_DIAG_NOT_MEASURED,
		      diag_u32(out, 7u));
	/* Page 7's last two fields are the backend's start-compare misses;
	 * the fake backend measures none (see radiant_diag.h). */
	zassert_ok(radiant_ant_diag_page(RADIANT_DIAG_PAGE_HANDOFF, out));
	zassert_equal(RADIANT_DIAG_NOT_MEASURED, diag_u32(out, 6u));
	zassert_equal(RADIANT_DIAG_NOT_MEASURED, diag_u32(out, 7u));
	/* Page 8's backend timing fields: the fake has no drain to time. */
	zassert_ok(radiant_ant_diag_page(RADIANT_DIAG_PAGE_TIMING, out));
	zassert_equal(RADIANT_DIAG_FLAG_UNMEASURED,
		      out[2] & RADIANT_DIAG_FLAG_UNMEASURED);
	zassert_equal(RADIANT_DIAG_NOT_MEASURED,
		      diag_u32(out, RADIANT_DIAG_TIMING_DRAIN_MAX_FRAMES));
	zassert_equal(RADIANT_DIAG_NOT_MEASURED,
		      diag_u32(out, RADIANT_DIAG_TIMING_FRAME_MAX_US));
	zassert_equal(RADIANT_DIAG_NOT_MEASURED,
		      diag_u32(out, RADIANT_DIAG_TIMING_CRC_MAX_US));
	zassert_equal(RADIANT_DIAG_NOT_MEASURED,
		      diag_u32(out, RADIANT_DIAG_TIMING_RX_CB_MAX_US));
	zassert_equal(RADIANT_DIAG_NOT_MEASURED,
		      diag_u32(out, RADIANT_DIAG_TIMING_DRAIN_OVER_250US));
	/* No page past the last, and no NULL buffer. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED,
		      radiant_ant_diag_page(RADIANT_DIAG_PAGES, out));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED,
		      radiant_ant_diag_page(0u, NULL));

	api_assert_no_viol();
}

/* Pages 9 and 10 (2026-11-15): every field this build cannot measure says so.
 * native_sim has no cycle counter, so the scheduler's cycle-timed fields read
 * "not measured" even after passes ran, and the fake backend measures none of
 * its fields. */
ZTEST(api, test_diag_pass_and_rx_integrity_pages_say_what_is_unmeasured)
{
	uint8_t out[RADIANT_DIAG_BODY_LEN];

	(void)master_with_next_slot_posted();
	(void)run_one_quiet_period();

	if (!IS_ENABLED(CONFIG_CPU_CORTEX_M_HAS_DWT)) {
		/* A0 with no counter: "not measured", whatever the clock. */
		radiant_diag_cycles_init(64000000u);
		zassert_equal(RADIANT_DIAG_NOT_MEASURED,
			      radiant_diag_cycles_to_us(640u));
		zassert_ok(radiant_ant_diag_page(RADIANT_DIAG_PAGE_PASS, out));
		for (unsigned int f = RADIANT_DIAG_PASS_SWEEP_MAX_US;
		     f <= RADIANT_DIAG_PASS_BOOK_MAX_US; f++) {
			zassert_equal(RADIANT_DIAG_NOT_MEASURED, diag_u32(out, f),
				      "page 9 field %u", f);
		}
	}
	zassert_ok(radiant_ant_diag_page(RADIANT_DIAG_PAGE_PASS, out));
	zassert_equal(RADIANT_DIAG_FLAG_UNMEASURED,
		      out[2] & RADIANT_DIAG_FLAG_UNMEASURED);
	for (unsigned int f = RADIANT_DIAG_PASS_TO_ARM_MAX_US;
	     f <= RADIANT_DIAG_PASS_EARLY_ETIME; f++) {
		zassert_equal(RADIANT_DIAG_NOT_MEASURED, diag_u32(out, f),
			      "page 9 field %u", f);
	}

	zassert_ok(radiant_ant_diag_page(RADIANT_DIAG_PAGE_RX_INTEGRITY, out));
	if (IS_ENABLED(CONFIG_RADIANT_CRC_REPAIR)) {
		const struct radiant_api_stats *as = radiant_api_stats_get();

		zassert_equal(as->crc_repaired, diag_u32(out, 0u));
		zassert_equal(as->crc_unrepairable, diag_u32(out, 1u));
		zassert_equal(as->crc_repair_refuted, diag_u32(out, 2u));
		zassert_equal(as->crc_repair_implausible, diag_u32(out, 3u));
	} else {
		for (unsigned int f = RADIANT_DIAG_RXI_CRC_REPAIRED;
		     f <= RADIANT_DIAG_RXI_CRC_REPAIR_IMPLAUSIBLE; f++) {
			zassert_equal(RADIANT_DIAG_NOT_MEASURED, diag_u32(out, f),
				      "page 10 field %u", f);
		}
	}
	for (unsigned int f = RADIANT_DIAG_RXI_LATE_ISR_DROPS;
	     f <= RADIANT_DIAG_RXI_MATCH_MAX_US; f++) {
		zassert_equal(RADIANT_DIAG_NOT_MEASURED, diag_u32(out, f),
			      "page 10 field %u", f);
	}

	api_assert_no_viol();
}

/* Page 12 (2026-11-16): the core's stale-event split as it stands. ED without
 * CONFIG_RADIANT_ED_SCAN and the reserved tail read "not measured". That the
 * split adds up to page 11 field 5 is test_sched.c's to show. */
/* Page 13 (2026-11-17): radiant_api_stats' transfer outcomes, with a held
 * command failed at GO_TO_SEARCH so lost_track is not zero. */
ZTEST(api, test_diag_xfer_page_reports_the_api_counters)
{
	const struct radiant_api_stats *st = radiant_api_stats_get();
	uint8_t out[RADIANT_DIAG_BODY_LEN];

	api_long_match();

	(void)fec_acquire(0u, true);
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, peer_payload));
	drop_to_search(CH);

	zassert_ok(radiant_ant_diag_page(RADIANT_DIAG_PAGE_XFER, out));
	zassert_equal(RADIANT_DIAG_FLAG_UNMEASURED,
		      out[2] & RADIANT_DIAG_FLAG_UNMEASURED);
	zassert_true(st->xfer_pending_lost_track > 0u);
	zassert_equal(st->xfer_watchdogs,
		      diag_u32(out, RADIANT_DIAG_XFER_WATCHDOGS));
	zassert_equal(st->xfer_no_opener,
		      diag_u32(out, RADIANT_DIAG_XFER_NO_OPENER));
	zassert_equal(st->xfer_pending_lost_track,
		      diag_u32(out, RADIANT_DIAG_XFER_LOST_TRACK));
	zassert_equal(st->xfer_pending_reacquired,
		      diag_u32(out, RADIANT_DIAG_XFER_REACQUIRED));
	zassert_equal(st->xfer_bad_ack, diag_u32(out, RADIANT_DIAG_XFER_BAD_ACK));
	zassert_equal(st->xfer_radio_failed,
		      diag_u32(out, RADIANT_DIAG_XFER_RADIO_FAILED));
	zassert_equal(IS_ENABLED(CONFIG_RADIANT_CRC_REPAIR)
			      ? st->crc_repair_unproven : RADIANT_DIAG_NOT_MEASURED,
		      diag_u32(out, RADIANT_DIAG_XFER_CRC_REPAIR_UNPROVEN));
	zassert_equal(RADIANT_DIAG_NOT_MEASURED, diag_u32(out, 7u));
	end_of_test();
}

ZTEST(api, test_diag_stale_page_reports_the_split)
{
	const struct radiant_diag_core *dc = radiant_diag_core_get();
	uint8_t out[RADIANT_DIAG_BODY_LEN];

	(void)master_with_next_slot_posted();
	(void)run_one_quiet_period();

	zassert_ok(radiant_ant_diag_page(RADIANT_DIAG_PAGE_STALE, out));
	zassert_equal(RADIANT_DIAG_FLAG_UNMEASURED,
		      out[2] & RADIANT_DIAG_FLAG_UNMEASURED);
	zassert_equal(dc->stale_rx_frame,
		      diag_u32(out, RADIANT_DIAG_STALE_RX_FRAME));
	zassert_equal(dc->stale_rx_end, diag_u32(out, RADIANT_DIAG_STALE_RX_END));
	zassert_equal(dc->stale_rx_filter,
		      diag_u32(out, RADIANT_DIAG_STALE_RX_FILTER_INDEX));
	zassert_equal(dc->stale_tx, diag_u32(out, RADIANT_DIAG_STALE_TX));
	if (IS_ENABLED(CONFIG_RADIANT_ED_SCAN)) {
		zassert_equal(dc->stale_ed, diag_u32(out, RADIANT_DIAG_STALE_ED));
	} else {
		zassert_equal(RADIANT_DIAG_NOT_MEASURED,
			      diag_u32(out, RADIANT_DIAG_STALE_ED));
	}
	for (unsigned int f = 5u; f < RADIANT_DIAG_FIELDS &&
	     !IS_ENABLED(CONFIG_RADIANT_DIAG_CRC_BITS); f++) {
		zassert_equal(RADIANT_DIAG_NOT_MEASURED, diag_u32(out, f),
			      "page 12 field %u", f);
	}
	end_of_test();
}

#if defined(CONFIG_RADIANT_DIAG_CRC_BITS)
/* As air_one_bit_off_tt(), with the error chosen: frame byte `idx` ^ `mask`,
 * and the CRC as received ^ `crc_xor`. Exactly one of the two flips a bit. */
static void air_bit_off(uint16_t dev, uint8_t idx, uint8_t mask,
			uint16_t crc_xor)
{
	const struct fake_radio_arm *w;
	struct fake_radio_air        a;

	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(w, "setup: no tracked window armed");
	zassert_false(w->terminated, "setup: the tracked window had already ended");

	fake_radio_air_init(&a);
	a.t_sync = w->t_open + ((w->t_close - w->t_open) / 2u);
	a.len = build_peer_frame_for(a.bytes, dev, RADIANT_CTRL_BROADCAST,
				     peer_payload);
	a.crc_rx = (uint16_t)(radiant_crc16(RADIANT_CRC_INIT, a.bytes, a.len) ^
			      crc_xor);
	a.bytes[idx] ^= mask;
	a.crc_bad = true;
	a.crc_rx_set = true;
	zassert_ok(fake_radio_air_add(&a));

	fake_radio_advance_to(a.t_sync + RADIANT_TRANSFER_REPLY_US + 1000u);
	drain();
}

/*
 * CONFIG_RADIANT_DIAG_CRC_BITS (Gate G1 H3): page 12 fields 5-7 say which bit
 * each delivered repair flipped. A body bit moves the direction count only; a
 * CRC bit also moves its syndrome pair's byte (bit 0 = last on air).
 */
ZTEST(api, test_diag_crc_bits_count_direction_and_syndrome_bit)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	uint8_t  out[RADIANT_DIAG_BODY_LEN];
	uint8_t  frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint32_t dir;
	uint32_t lo;
	uint32_t hi;
	uint32_t repaired;
	uint16_t crc;
	uint16_t dev;
	bool     rx1;

	api_long_match();

	acquire_and_learn(&dev);
	(void)build_peer_frame_for(frame, dev, RADIANT_CTRL_BROADCAST,
				   peer_payload);
	crc = radiant_crc16(RADIANT_CRC_INIT, frame, AIR_LEN);

	zassert_ok(radiant_ant_diag_page(RADIANT_DIAG_PAGE_STALE, out));
	dir = diag_u32(out, RADIANT_DIAG_CRC_BIT_DIR);
	lo = diag_u32(out, RADIANT_DIAG_CRC_SYN_0_7);
	hi = diag_u32(out, RADIANT_DIAG_CRC_SYN_8_15);
	repaired = s->crc_repaired;

	/* A body bit: payload byte d2, bit 0. */
	air_bit_off(dev, 9u, 0x01u, 0u);
	zassert_equal(repaired + 1u, s->crc_repaired, "setup: body repair");
	rx1 = ((frame[9] ^ 0x01u) & 0x01u) != 0u;
	zassert_ok(radiant_ant_diag_page(RADIANT_DIAG_PAGE_STALE, out));
	zassert_equal(dir + (rx1 ? 1u : 0x10000u),
		      diag_u32(out, RADIANT_DIAG_CRC_BIT_DIR), "body direction");
	zassert_equal(lo, diag_u32(out, RADIANT_DIAG_CRC_SYN_0_7));
	zassert_equal(hi, diag_u32(out, RADIANT_DIAG_CRC_SYN_8_15));
	dir = diag_u32(out, RADIANT_DIAG_CRC_BIT_DIR);

	/* CRC bit 0, the frame's last bit on air: pair {0,1}, field 6 byte 0. */
	air_bit_off(dev, 9u, 0u, 0x0001u);
	zassert_equal(repaired + 2u, s->crc_repaired, "setup: CRC repair");
	rx1 = ((crc ^ 0x0001u) & 0x0001u) != 0u;
	zassert_ok(radiant_ant_diag_page(RADIANT_DIAG_PAGE_STALE, out));
	zassert_equal(dir + (rx1 ? 1u : 0x10000u),
		      diag_u32(out, RADIANT_DIAG_CRC_BIT_DIR), "CRC direction");
	zassert_equal(lo + 1u, diag_u32(out, RADIANT_DIAG_CRC_SYN_0_7));
	zassert_equal(hi, diag_u32(out, RADIANT_DIAG_CRC_SYN_8_15));

	/* CRC bit 15: pair {14,15}, field 7 byte 3. */
	air_bit_off(dev, 9u, 0u, 0x8000u);
	zassert_equal(repaired + 3u, s->crc_repaired, "setup: CRC repair 15");
	zassert_ok(radiant_ant_diag_page(RADIANT_DIAG_PAGE_STALE, out));
	zassert_equal(lo + 1u, diag_u32(out, RADIANT_DIAG_CRC_SYN_0_7));
	zassert_equal(hi + 0x01000000u, diag_u32(out, RADIANT_DIAG_CRC_SYN_8_15));

	end_of_test();
}
#endif /* CONFIG_RADIANT_DIAG_CRC_BITS */

/* A listening master posts a turnaround after every slot it transmits, and
 * page 1 sees each one posted and each one end. */
ZTEST(api, test_diag_counts_a_masters_turnaround_windows)
{
	const struct radiant_diag_core *dc = radiant_diag_core_get();
	uint8_t out[RADIANT_DIAG_BODY_LEN];

	(void)master_with_next_slot_posted();
	(void)run_one_quiet_period();
	(void)run_one_quiet_period();

	zassert_true(dc->mrx_posted >= 2u, "turnarounds posted: %u",
		     dc->mrx_posted);
	zassert_true(dc->mrx_done_ok >= 1u, "turnarounds done OK: %u",
		     dc->mrx_done_ok);
	zassert_equal(0u, dc->mrx_frames, "nothing was aired in them");
	zassert_equal(0u, dc->mrx_refused);

	zassert_ok(radiant_ant_diag_page(RADIANT_DIAG_PAGE_MASTER_RX, out));
	zassert_equal(dc->mrx_posted, diag_u32(out, 0u));
	zassert_equal(dc->mrx_done_ok, diag_u32(out, 4u));
	end_of_test();
}

/* Every scheduler pass is timed and its steps counted, and page 8 reports
 * the core's three fields as they stand. */
ZTEST(api, test_diag_times_the_scheduler_pass)
{
	const struct radiant_diag_core *dc = radiant_diag_core_get();
	uint8_t out[RADIANT_DIAG_BODY_LEN];

	(void)master_with_next_slot_posted();
	(void)run_one_quiet_period();

	zassert_true(dc->pass_steps_max >= 1u, "pass steps: %u",
		     dc->pass_steps_max);
	zassert_true(dc->pass_steps_max <= (2u * RADIANT_SCHED_MAX_CHANNELS) + 4u,
		     "pass steps beyond the loop bound: %u", dc->pass_steps_max);
	zassert_ok(radiant_ant_diag_page(RADIANT_DIAG_PAGE_TIMING, out));
	zassert_equal(dc->pass_max_us,
		      diag_u32(out, RADIANT_DIAG_TIMING_PASS_MAX_US));
	zassert_equal(dc->pass_steps_max,
		      diag_u32(out, RADIANT_DIAG_TIMING_PASS_STEPS_MAX));
	zassert_equal(dc->pass_over_100us,
		      diag_u32(out, RADIANT_DIAG_TIMING_PASS_OVER_100US));
	end_of_test();
}

/* One two-block burst; the second block arrives `host_delay_us` after the
 * acknowledgement that asked for it. */
static void diag_two_block_burst(uint32_t host_delay_us)
{
	uint8_t blk_a[8] = { 0xA0u, 0xA1u, 0xA2u, 0xA3u, 0xA4u, 0xA5u, 0xA6u, 0xA7u };
	uint8_t blk_b[8] = { 0xB0u, 0xB1u, 0xB2u, 0xB3u, 0xB4u, 0xB5u, 0xB6u, 0xB7u };
	uint8_t                      frame[AIR_LEN];
	const struct fake_radio_arm *p0;
	radiant_time_t               ack_at;

	(void)master_with_next_slot_posted();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_burst_tx(CH, 8u, blk_a, RADIANT_ANT_BURST_SEGMENT_START));
	p0 = last_tx_with_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0);
	zassert_not_null(p0, "burst packet 0 was not armed");

	ack_at = p0->t_sync_at + 2209u;
	(void)build_peer_frame(frame,
			       radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0),
			       peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(ack_at, frame, AIR_LEN));
	fake_radio_advance_to(ack_at + host_delay_us);
	drain();

	(void)radiant_ant_burst_tx(CH, 8u, blk_b, RADIANT_ANT_BURST_SEGMENT_END);
	fake_radio_advance(20000u);
	drain();
}

ZTEST(api, test_diag_an_on_time_continuation_is_not_late)
{
	const struct radiant_diag_core *dc = radiant_diag_core_get();

	diag_two_block_burst(200u);
	zassert_equal(1u, dc->cont_submits, "continuations: %u",
		      dc->cont_submits);
	zassert_equal(0u, dc->cont_late, "late: %u", dc->cont_late);
	zassert_true(dc->turn_seen);
	zassert_true(dc->turn_max_us < 1550u,
		     "turnaround %u us for a block 200 us after the ack",
		     dc->turn_max_us);
	(void)radiant_ant_channel_close(CH);
	fake_radio_advance(1000u);
	drain();

	api_assert_no_viol();
}

/* The bench symptom of 2026-11-12: the next block reaches the engine after
 * its ack + 1550 us instant. Page 2 must count it and show the turnaround. */
ZTEST(api, test_diag_a_delayed_continuation_is_counted_late)
{
	const struct radiant_diag_core *dc = radiant_diag_core_get();
	uint8_t out[RADIANT_DIAG_BODY_LEN];

	diag_two_block_burst(5000u);
	zassert_equal(1u, dc->cont_submits);
	zassert_equal(1u, dc->cont_late, "a block 5 ms after its ack was "
		      "not counted late");
	zassert_true(dc->turn_max_us >= 5000u, "turnaround %u us",
		     dc->turn_max_us);

	zassert_ok(radiant_ant_diag_page(RADIANT_DIAG_PAGE_TRANSFER, out));
	zassert_equal(1u, diag_u32(out, 1u));
	zassert_equal(dc->turn_max_us, diag_u32(out, 3u));
	(void)radiant_ant_channel_close(CH);
	fake_radio_advance(1000u);
	drain();

	api_assert_no_viol();
}

#endif /* CONFIG_RADIANT_DIAG_COUNTERS */

/* ---------------------------------------------------------------------------
 * Two masters drifting through each other (TODO.md section 1, 2026-11-15)
 *
 * Every 2026-11-15 Zwift ride on RadiANT lost most of FE-C #52233's frames
 * (period 8192) each time power #20329 (period 8182) drifted through it,
 * once every ~204 s. Capture 215313 (Pro Micro, direct nRF): eight FE-C
 * misses in a row while power was 0.57 to 2.67 ms AHEAD of it; only the
 * later channel was hurt.
 *
 * This opens the two channels the way Zwift does (bidirectional slave,
 * pinned ID, infinite search timeout), puts both masters on the air with
 * their real periods, and records every FE-C and power slot against the
 * phase between them across a -6 ms to +6 ms crossing.
 * ---------------------------------------------------------------------------
 */

#define XING_CH_PWR    2u
#define XING_CH_FEC    3u
#define XING_DEV_PWR   20329u
#define XING_DEV_FEC   52233u
#define XING_PER_PWR   8182u
#define XING_PER_FEC   8192u
/* Periods run before the measured stretch: long enough for both pinned
 * channels to be steered to and acquired. */
#define XING_ACQ_SLOTS 16u
/* 12 ms of relative drift at 305 us per period, plus margin. */
#define XING_SLOTS     44u
/* Power starts this far BEHIND FE-C when the measured stretch begins. */
#define XING_D0_US     (-6000)

enum xing_preset {
	XING_NRF, /* direct nRF: lead 328, in-grant 328, 8 filters, 2 groups */
	XING_TI,  /* fake_radio_caps_preset_cc26xx(false): lead 600, in-grant
		   * 400, 2 filters 4 bits apart, 508 us close hold */
};

/* One run's shape. */
struct xing_cfg {
	const char      *name;
	enum xing_preset p;
	bool             cmd;       /* Zwift's 0x33 on FE-C every 4 periods */
	uint32_t         term_us;   /* empty-window terminal lag */
	uint32_t         frame_us;  /* received-frame event lag */
	uint32_t         jitter_us; /* each master's t_sync wanders +/- this */
	uint32_t         drop_mod;  /* FE-C airs nothing in 1 of drop_mod, 0 = never */
};

struct xing_slot {
	int32_t d_us;     /* FE-C t_sync minus power t_sync: >0 = power ahead */
	bool    aired;    /* FE-C's master transmitted this period */
	bool    fec;      /* FE-C's frame reached the host */
	bool    pwr;      /* power's frame reached the host */
	uint8_t fec_fail; /* RX_FAIL on FE-C this period */
	uint8_t missed;   /* RADIANT_SCHED_DONE_MISSED reports this period */
	uint8_t merged;   /* merged windows armed this period */
};

struct xing_result {
	struct xing_slot slot[XING_SLOTS];
	uint32_t fec_missed;
	uint32_t pwr_missed;
	uint32_t fec_streak; /* longest run of aired-but-unheard FE-C slots */
	uint32_t pwr_streak;
	uint32_t fec_band;   /* FE-C misses with power 0..3 ms ahead */
	uint32_t go_to_search;
};

static void xing_apply_preset(enum xing_preset p)
{
	struct radiant_radio_caps *c;

	k_sched_lock();
	if (p == XING_TI) {
		fake_radio_caps_preset_cc26xx(false);
	} else {
		fake_radio_caps_preset_nrf();
		c = fake_radio_caps_mut();
		c->min_arm_lead_us = 328u;
		c->min_arm_lead_in_grant_us = 328u;
		c->max_addr_groups = 2u;
	}
	k_sched_unlock();
}

static void xing_open(uint8_t ch, uint16_t dev, uint8_t dev_type, uint16_t period)
{
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(ch, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(ch, dev, dev_type, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(ch, period));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_search_timeout_set(
			      ch, RADIANT_CHANNEL_SEARCH_INFINITE));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(ch, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR, radiant_ant_channel_open(ch));
}

static void xing_run_to(radiant_time_t t)
{
	radiant_time_t now = radiant_radio_now();

	if (t > now) {
		run_virtual_us((uint64_t)(t - now));
	}
}

/* Deterministic jitter in [-j, +j], different per master and period. */
static int32_t xing_jitter(uint32_t j, uint32_t k, uint32_t salt)
{
	uint32_t x = (k + 1u) * 2654435761u ^ (salt * 40503u);

	x ^= x >> 13;
	x *= 0x5bd1e995u;
	x ^= x >> 15;
	if (j == 0u) {
		return 0;
	}
	return (int32_t)(x % (2u * j + 1u)) - (int32_t)j;
}

static void xing_run(const struct xing_cfg *cfg, struct xing_result *r)
{
	const bool             commands = cfg->cmd;
	static const uint8_t cmd[8] = {
		0x33u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u, 0x00u
	};
	const uint32_t per_fec = radiant_channel_counts_to_us(XING_PER_FEC);
	const uint32_t per_pwr = radiant_channel_counts_to_us(XING_PER_PWR);
	uint8_t        frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t        len;
	radiant_time_t t_fec0;
	radiant_time_t t_pwr0;
	uint32_t       total = XING_ACQ_SLOTS + XING_SLOTS;
	uint32_t       streak_f = 0u;
	uint32_t       streak_p = 0u;
	uint32_t       k;

	/* cfg->p is already in place: xing_reset_for() applied it before the
	 * stack reset, which is when radiant_search_init() reads the caps. */
	memset(r, 0, sizeof(*r));
	fake_radio_set_rx_terminal_delay_us(cfg->term_us);
	fake_radio_set_rx_frame_delay_us(cfg->frame_us);

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	xing_open(XING_CH_PWR, XING_DEV_PWR, 0x0Bu, XING_PER_PWR);
	xing_open(XING_CH_FEC, XING_DEV_FEC, 0x11u, XING_PER_FEC);

	/*
	 * d(k) = t_fec(k) - t_pwr(k) = (t_fec0 - t_pwr0) + (per_fec - per_pwr) k,
	 * so power gains ~305 us a period on FE-C. Phase it to reach
	 * XING_D0_US at the first measured slot.
	 */
	t_fec0 = radiant_radio_now() + 1000u;
	t_pwr0 = (radiant_time_t)((int64_t)t_fec0 - XING_D0_US +
				  (int64_t)(per_fec - per_pwr) * XING_ACQ_SLOTS);

	len = fake_radio_build_ant_frame(frame, XING_DEV_FEC, 0x11u, 5u,
					 peer_payload);
	for (k = 0u; k < total + 2u; k++) {
		/* Never drop during acquisition: setup must not depend on it. */
		if (cfg->drop_mod != 0u && k >= XING_ACQ_SLOTS &&
		    (k % cfg->drop_mod) == 0u) {
			continue;
		}
		(void)fake_radio_air_frame(
			(radiant_time_t)((int64_t)t_fec0 + (int64_t)k * per_fec +
					 xing_jitter(cfg->jitter_us, k, 1u)),
			frame, len);
	}
	len = fake_radio_build_ant_frame(frame, XING_DEV_PWR, 0x0Bu, 5u,
					 peer_payload);
	for (k = 0u; k < total + 2u; k++) {
		(void)fake_radio_air_frame(
			(radiant_time_t)((int64_t)t_pwr0 + (int64_t)k * per_pwr +
					 xing_jitter(cfg->jitter_us, k, 2u)),
			frame, len);
	}

	for (k = 0u; k < total; k++) {
		/* Mid-period: both slots of period k are over, neither of k+1
		 * has started (|d| <= 10 ms). */
		radiant_time_t mid = t_fec0 + (radiant_time_t)k * per_fec +
				     per_fec / 2u;
		uint32_t missed0 = radiant_api_stats_get()->sched_missed;
		uint32_t merged0 = radiant_sched_stats_get()->windows_merged;

		memset(msglog, 0, sizeof(msglog));
		n_msg = 0u;
		xing_run_to(mid);
		drain();

		r->go_to_search += count_channel_events(
			XING_CH_FEC, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH);
		r->go_to_search += count_channel_events(
			XING_CH_PWR, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH);

		if (k == XING_ACQ_SLOTS - 1u) {
			zassert_equal(RADIANT_CH_STATE_TRACKING,
				      radiant_channel_state_get(XING_CH_FEC),
				      "setup: FE-C never acquired");
			zassert_equal(RADIANT_CH_STATE_TRACKING,
				      radiant_channel_state_get(XING_CH_PWR),
				      "setup: power never acquired");
			r->go_to_search = 0u;
		}
		if (k >= XING_ACQ_SLOTS) {
			struct xing_slot *sl = &r->slot[k - XING_ACQ_SLOTS];
			radiant_time_t tf = t_fec0 + (radiant_time_t)k * per_fec;
			radiant_time_t tp = t_pwr0 + (radiant_time_t)k * per_pwr;

			sl->d_us = (int32_t)((int64_t)tf - (int64_t)tp);
			sl->aired = cfg->drop_mod == 0u || (k % cfg->drop_mod) != 0u;
			sl->fec = count_bcast_on(XING_CH_FEC) > 0u;
			sl->pwr = count_bcast_on(XING_CH_PWR) > 0u;
			sl->fec_fail = (uint8_t)count_channel_events(
				XING_CH_FEC, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL);
			sl->missed = (uint8_t)(radiant_api_stats_get()->sched_missed -
					       missed0);
			sl->merged = (uint8_t)(radiant_sched_stats_get()->windows_merged -
					       merged0);
			TC_PRINT("xing %s k=%2u d=%6d fec=%c pwr=%c "
				 "fail=%u missed=%u merged=%u gF=%u gP=%u\n",
				 cfg->name, k - XING_ACQ_SLOTS,
				 sl->d_us, sl->fec ? 'H' : (sl->aired ? '.' : '-'),
				 sl->pwr ? 'H' : '.', sl->fec_fail, sl->missed,
				 sl->merged, radiant_channel_guard_us(XING_CH_FEC),
				 radiant_channel_guard_us(XING_CH_PWR));

			/* A slot the master never aired neither breaks nor
			 * extends a run: it is the air's loss, not ours. */
			if (sl->aired) {
				streak_f = sl->fec ? 0u : streak_f + 1u;
			}
			streak_p = sl->pwr ? 0u : streak_p + 1u;
			if (sl->aired && !sl->fec) {
				r->fec_missed++;
				if (sl->d_us >= 0 && sl->d_us <= 3000) {
					r->fec_band++;
				}
			}
			if (!sl->pwr) {
				r->pwr_missed++;
			}
			if (streak_f > r->fec_streak) {
				r->fec_streak = streak_f;
			}
			if (streak_p > r->pwr_streak) {
				r->pwr_streak = streak_p;
			}
		}

		/* Zwift's trainer command, from the host at mid-period. A
		 * transfer still in flight refuses it, as on the wire. */
		if (commands && (k % 4u) == 0u) {
			(void)radiant_ant_acknowledge_message_tx(XING_CH_FEC, 8u, cmd);
		}
	}

	TC_PRINT("xing %s: fec missed %u (band %u, streak %u), "
		 "pwr missed %u (streak %u), go_to_search %u\n", cfg->name,
		 r->fec_missed, r->fec_band,
		 r->fec_streak, r->pwr_missed, r->pwr_streak, r->go_to_search);

	(void)radiant_ant_channel_close(XING_CH_FEC);
	(void)radiant_ant_channel_close(XING_CH_PWR);
	fake_radio_air_clear();
	fake_radio_advance(5000u);
	drain();
	fake_radio_restore_delays();

	/* The same ending as the long runs above: a run this long fills the
	 * arm log, which is the harness, not the firmware. */
	zassert_true(fake_radio_is_idle(), "radio not idle: %s",
		     fake_radio_busy_reason());
	for (uint32_t i = 0u; i < fake_radio_viol_count() &&
			      i < (uint32_t)FAKE_RADIO_VIOL_MAX; i++) {
		enum fake_radio_viol code = fake_radio_viol(i)->code;

		zassert_true(code == FAKE_RADIO_VIOL_LOG_FULL ||
				     code == FAKE_RADIO_VIOL_NONE,
			     "contract violation: %s",
			     fake_radio_viol_name(code));
	}
}

/* A fresh stack on a fresh mock for one run, in api_reset()'s order: the
 * run's preset before radiant_ant_stack_reset(), because radiant_search_init() reads
 * the caps then and keeps them (otherwise the stack saw the previous run's
 * preset), and again after the fake reset puts the defaults back. */
static void xing_reset_for(enum xing_preset p)
{
	xing_apply_preset(p);
	(void)radiant_ant_stack_reset();
	k_sched_lock();
	fake_radio_reset();
	xing_apply_preset(p);
	(void)radiant_radio_init(radiant_sched_radio_cbs(), NULL);
	(void)radiant_radio_enable();
	k_sched_unlock();
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;
}

ZTEST(api, test_two_masters_drifting_through_each_other)
{
	static struct xing_result r;
	/* frame_us 250: the 15 bytes after the address (120 us) plus ISR and
	 * pass latency. jitter 150: what the hardware guard estimate settles
	 * at. drop 5: the ~18 % scattered FE-C loss of every Zwift ride. */
	static const struct xing_cfg runs[] = {
		{ "nrf",          XING_NRF, false, 0u,   0u,   0u,   0u },
		{ "nrf+cmd",      XING_NRF, true,  0u,   0u,   0u,   0u },
		{ "nrf+lat",      XING_NRF, true,  250u, 250u, 0u,   0u },
		{ "nrf+lat+jit",  XING_NRF, true,  250u, 250u, 150u, 0u },
		{ "nrf+all",      XING_NRF, true,  250u, 250u, 150u, 5u },
		{ "ti",           XING_TI,  false, 0u,   0u,   0u,   0u },
		{ "ti+cmd",       XING_TI,  true,  0u,   0u,   0u,   0u },
		{ "ti+lat",       XING_TI,  true,  250u, 250u, 0u,   0u },
		{ "ti+all",       XING_TI,  true,  250u, 250u, 150u, 5u },
	};
	uint32_t failures = 0u;

	/* Every run is reported before any is asserted, so one failing
	 * preset does not hide what the others did. */
	for (size_t i = 0u; i < ARRAY_SIZE(runs); i++) {
		xing_reset_for(runs[i].p);
		xing_run(&runs[i], &r);
		if (r.go_to_search != 0u || r.fec_streak > 1u || r.pwr_streak > 1u) {
			failures |= 1u << i;
		}
	}
	xing_reset_for(XING_NRF);
	zassert_equal(0u, failures,
		      "runs failing (bit = row of runs[]): 0x%03x", failures);
}

/* ---------------------------------------------------------------------------
 * Proximity search (0x71)
 *
 * With every extended field on, a received broadcast is
 *   [ch][d0..d7][flag][num lo][num hi][type][trans][meas][rssi][threshold]...
 * so the RSSI field's byte 2, the threshold in force, is data[16].
 * ---------------------------------------------------------------------------
 */
#define EXT_RSSI_THRESHOLD 16u

/* A wildcard slave configured but not opened, with every extended field. */
static void prox_slave_configured(void)
{
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_lib_config_set((uint8_t)RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(
			      CH, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
}

static const struct msg_rec *first_bcast(void)
{
	for (uint32_t i = 0u; i < n_msg && i < MSGLOG_MAX; i++) {
		if (msglog[i].id == (uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID) {
			return &msglog[i];
		}
	}
	return NULL;
}

ZTEST(api, test_prox_search_is_advertised_and_a_bin_is_accepted)
{
	uint8_t caps[RADIANT_WIRE_MESG_CAPABILITIES_SIZE];

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_capabilities_get(caps));
	zassert_true((caps[RADIANT_WIRE_CAPABILITIES_OFFSET_ADVANCED_OPTIONS_2] &
		      RADIANT_WIRE_CAPABILITIES_PROX_SEARCH_ENABLED) != 0u,
		     "proximity search enforced but not advertised");

	prox_slave_configured();
	for (uint8_t bin = 0u; bin <= 10u; bin++) {
		zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
			      radiant_ant_prox_search_set(CH, bin, 0u), "bin %u", bin);
	}
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED,
		      radiant_ant_prox_search_set(CH, 11u, 0u));
	/* Nordic's custom form: 0x80 plus a magnitude; 0 is refused. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_prox_search_set(CH, 0x80u, 60u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED,
		      radiant_ant_prox_search_set(CH, 0x80u, 0u));
	/* A bin ignores the custom byte (a three-byte host 0x71). */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_prox_search_set(CH, 3u, 0x55u));
	{
		int8_t dbm = 0;

		zassert_equal(RADIANT_CH_OK, radiant_channel_prox_min_rssi(CH, &dbm));
		zassert_equal(-52, dbm, "the custom byte leaked into a bin");
	}
	api_assert_no_viol();
}

ZTEST(api, test_prox_search_is_refused_and_not_advertised_without_rssi)
{
	uint8_t caps[RADIANT_WIRE_MESG_CAPABILITIES_SIZE];

	fake_radio_caps_mut()->has_rssi = false;
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_capabilities_get(caps));
	zassert_equal(0u, caps[RADIANT_WIRE_CAPABILITIES_OFFSET_ADVANCED_OPTIONS_2] &
				  RADIANT_WIRE_CAPABILITIES_PROX_SEARCH_ENABLED,
		      "advertised a filter this radio cannot run");

	prox_slave_configured();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED,
		      radiant_ant_prox_search_set(CH, 1u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_prox_search_set(CH, 0u, 0u));
	api_assert_no_viol();
}

/* A near device acquires; the first broadcast carries the threshold it passed
 * in the RSSI field's byte 2; and the acquisition clears the threshold. */
ZTEST(api, test_prox_search_near_device_acquires_and_clears_the_threshold)
{
	const struct fake_radio_arm *w;
	const struct msg_rec *m;
	uint16_t dev = 0u;
	uint8_t t = 0xEEu;
	uint8_t c = 0u;

	prox_slave_configured();
	/* Bin 3 is -52 dBm; the fake radio hears at -17. */
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_prox_search_set(CH, 3u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_open(CH));

	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "a device well above the threshold was not acquired");

	m = first_bcast();
	zassert_not_null(m, "no broadcast for the acquiring frame");
	zassert_true(m->len > EXT_RSSI_THRESHOLD);
	zassert_true((m->data[EXT_FLAG] & (uint8_t)RADIANT_WIRE_EXT_FLAG_RSSI) != 0u);
	zassert_equal((uint8_t)(int8_t)-52, m->data[EXT_RSSI_THRESHOLD],
		      "byte 2 is 0x%02x", m->data[EXT_RSSI_THRESHOLD]);

	/* One-shot (ANT MP Rev 5.1 6.4): gone once acquired. */
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_search_get(CH, &t, &c));
	zassert_equal(0u, t, "the acquisition left the threshold set");
	api_assert_no_viol();
}

/* A far device is never acquired, and the channel stays SEARCHING. */
ZTEST(api, test_prox_search_far_device_is_not_acquired)
{
	const struct fake_radio_arm *w;
	uint16_t dev = 0u;
	uint8_t t = 0u;
	uint8_t c = 0u;

	fake_radio_set_default_rssi(-75);
	prox_slave_configured();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_prox_search_set(CH, 3u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_open(CH));

	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev);
	fake_radio_advance_past_close(w->t_close);
	drain();

	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH),
		      "a device at -75 dBm acquired under bin 3 (-52 dBm)");
	zassert_is_null(first_bcast(), "a refused frame reached the host");
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_search_get(CH, &t, &c));
	zassert_equal(3u, t, "the threshold went with no acquisition");

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_close(CH));
	drain();
	api_assert_no_viol();
}

/* A 0x71 sent after the open, to a channel already searching, applies to that
 * search. The search record copied the threshold only when the search began,
 * so this used to answer NO_ERROR and acquire the far device anyway. */
ZTEST(api, test_prox_search_set_while_searching_applies_at_once)
{
	const struct fake_radio_arm *w;
	uint16_t dev = 0u;

	fake_radio_set_default_rssi(-75);
	prox_slave_configured();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_open(CH));

	/* The search is live (its window armed) with no threshold. */
	w = armed_search_window();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_prox_search_set(CH, 3u, 0u));

	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH),
		      "a device at -75 dBm acquired under a bin 3 (-52 dBm) set "
		      "mid-search");
	zassert_is_null(first_bcast(), "a refused frame reached the host");

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_close(CH));
	drain();
	api_assert_no_viol();
}

/* Set while tracking, the threshold waits for the next search: how a host
 * keeps a floor across RX_FAIL_GO_TO_SEARCH, when the acquisition has cleared
 * the last one (the treadmill's HR slave does this). */
ZTEST(api, test_prox_search_set_while_tracking_floors_the_next_search)
{
	const struct fake_radio_arm *w;
	uint16_t dev;
	uint16_t far = 0u;
	uint8_t  t = 0u;
	uint8_t  c = 0u;

	open_and_acquire_slave(&dev);
	run_housekeeping();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_prox_search_set(CH, 3u, 0u));
	zassert_equal(RADIANT_CH_OK, radiant_channel_prox_search_get(CH, &t, &c));
	zassert_equal(3u, t, "not stored while tracking");

	/* The sensor goes, and the channel is back in the sweep. */
	drop_to_search(CH);
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;

	/* A far device in the re-search is refused. */
	fake_radio_set_default_rssi(-75);
	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &far);
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_SEARCHING, radiant_channel_state_get(CH),
		      "the re-search after a drop ran without the floor set "
		      "while tracking");
	zassert_is_null(first_bcast(), "a refused frame reached the host");

	end_of_test();
}

/* Proximity off: byte 2 is -128 (0x80), the ANT documents' "off" (AN16
 * section 4.3.3; RSSI_THRESHOLD_CFG_NONE in radiant_event.c). */
ZTEST(api, test_prox_search_off_reports_threshold_none)
{
	const struct fake_radio_arm *w;
	const struct msg_rec *m;
	uint16_t dev = 0u;

	prox_slave_configured();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_open(CH));
	w = armed_search_window();
	air_device(w, 0u, 0x0500u, 0x0Bu, 1000u, &dev);
	fake_radio_advance_past_close(w->t_close);
	drain();

	m = first_bcast();
	zassert_not_null(m);
	zassert_true(m->len > EXT_RSSI_THRESHOLD);
	zassert_equal(0x80u, m->data[EXT_RSSI_THRESHOLD],
		      "byte 2 is 0x%02x", m->data[EXT_RSSI_THRESHOLD]);
	api_assert_no_viol();
}

/* ---------------------------------------------------------------------------
 * The event thread wakes only for work or a deadline (battery plan, Stream A)
 *
 * The thread used to take a pass every RADIANT_API_HOUSEKEEP_MS whatever it
 * had to do: ~20 wakes a second on a tracked coin-cell sensor. It now keeps
 * that tick only while a channel searches or closes or a post is owed, and
 * otherwise sleeps to its next deadline, or CONFIG_RADIANT_API_IDLE_WAKE_MS.
 * These sleep with the radio armed on purpose: whether the thread runs during
 * the sleep is the subject, and the clock does not move, so nothing is
 * delivered behind the test's back.
 * ---------------------------------------------------------------------------
 */

/* One pass, run now, and the wait it chose. The radio clock stays put. */
static int api_settled_wait(uint64_t *until)
{
	radiant_ant_test_kick();
	k_sleep(K_MSEC(1));
	return radiant_ant_test_wait(until);
}

/* The thread waits on a deadline at least one old tick away, and takes no
 * pass while it sleeps towards it: no wake of any kind, the tick included. */
static void assert_no_pass_before_the_deadline(const char *what)
{
	const struct radiant_api_stats *st = radiant_api_stats_get();
	uint64_t                        until = 0u;
	int                             mode = api_settled_wait(&until);
	uint64_t                        left_ms;
	uint32_t                        passes;
	uint32_t                        ticks;

	zassert_equal(RADIANT_ANT_TEST_WAIT_DEADLINE, mode,
		      "%s: the thread chose wait %d, not a deadline", what, mode);
	left_ms = (until - radiant_radio_now()) / 1000u;
	zassert_true(left_ms > (uint64_t)RADIANT_API_HOUSEKEEP_MS + 2u,
		     "%s: setup: the deadline is only %u ms away", what,
		     (unsigned int)left_ms);
	if (left_ms > 4u * (uint64_t)RADIANT_API_HOUSEKEEP_MS) {
		left_ms = 4u * (uint64_t)RADIANT_API_HOUSEKEEP_MS;
	} else {
		left_ms -= 2u;
	}

	passes = st->housekeeps;
	ticks = st->wakes_tick;
	k_sleep(K_MSEC(left_ms));
	zassert_equal(passes, st->housekeeps,
		      "%s: the thread took %u passes in %u ms with nothing due",
		      what, st->housekeeps - passes, (unsigned int)left_ms);
	zassert_equal(ticks, st->wakes_tick, "%s: the 50 ms tick still runs",
		      what);
}

ZTEST(api, test_a_tracked_master_takes_no_housekeeping_pass_without_an_event)
{
	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	(void)run_one_quiet_period();
	/* The next slot, posted by the host's write as a real host does. */
	host_writes_broadcast();
	zassert_true(radiant_sched_pending(CH), "setup: no next slot posted");

	assert_no_pass_before_the_deadline("tracked master");

	/* And the slot still runs from the armed request, no pump needed. */
	(void)run_one_master_slot();
	end_of_test();
}

ZTEST(api, test_a_tracked_slave_takes_no_housekeeping_pass_without_an_event)
{
	uint16_t dev = 0u;

	api_long_match();
	open_and_acquire_slave(&dev);
	/* The first tracked window comes from a pump; its successors come
	 * from the completion chain (test_a_tracked_channel_reposts_...). */
	run_housekeeping();
	zassert_true(radiant_sched_pending(CH), "setup: no tracked window");

	assert_no_pass_before_the_deadline("tracked slave");
	end_of_test();
}

ZTEST(api, test_closing_every_channel_moves_the_thread_to_the_idle_wait)
{
	const struct radiant_api_stats *st = radiant_api_stats_get();
	uint64_t                        until = 0u;
	uint32_t                        passes;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	(void)run_one_quiet_period();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_close(CH));
	fake_radio_advance(1000u);
	drain();
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_CHANNEL_CLOSED),
		      "setup: the channel did not close");

	zassert_equal(RADIANT_ANT_TEST_WAIT_IDLE, api_settled_wait(&until),
		      "nothing open, and the thread does not take the idle wait");
	zassert_equal(radiant_radio_now() +
			      (uint64_t)CONFIG_RADIANT_API_IDLE_WAKE_MS * 1000u,
		      until, "the idle wait is not CONFIG_RADIANT_API_IDLE_WAKE_MS");

	passes = st->housekeeps;
	k_sleep(K_MSEC(4u * RADIANT_API_HOUSEKEEP_MS));
	zassert_equal(passes, st->housekeeps,
		      "an idle thread took %u passes", st->housekeeps - passes);
	end_of_test();
}

/* A host call that creates work wakes a thread on its idle wait at once:
 * nothing else would until CONFIG_RADIANT_API_IDLE_WAKE_MS. */
static void assert_resumed_at_once(uint32_t passes, uint32_t events,
				   const char *what)
{
	const struct radiant_api_stats *st = radiant_api_stats_get();

	k_sleep(K_MSEC(1));
	zassert_true(st->wakes_event > events,
		     "%s left the idle thread asleep", what);
	zassert_true(st->housekeeps > passes, "%s: no pass ran", what);
}

ZTEST(api, test_an_open_resumes_an_idle_thread_at_once)
{
	const struct radiant_api_stats *st = radiant_api_stats_get();
	uint64_t                        until = 0u;
	uint32_t                        passes;
	uint32_t                        events;

	zassert_equal(RADIANT_ANT_TEST_WAIT_IDLE, api_settled_wait(&until),
		      "setup: a reset stack is not idle");
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, DEVNUM, DEVTYPE, TRANSTYPE));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal(RADIANT_ANT_TEST_WAIT_IDLE, api_settled_wait(&until),
		      "setup: an assigned, closed channel left the idle wait");

	passes = st->housekeeps;
	events = st->wakes_event;
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_open(CH));
	assert_resumed_at_once(passes, events, "an open");
	zassert_not_equal(RADIANT_ANT_TEST_WAIT_IDLE, radiant_ant_test_wait(&until),
			  "an open master left the thread on the idle wait");
	end_of_test();
}

ZTEST(api, test_an_acknowledged_command_resumes_the_thread_at_once)
{
	static const uint8_t cmd[8] = { 0x31u, 1u, 2u, 3u, 4u, 5u, 6u, 7u };
	const struct radiant_api_stats *st = radiant_api_stats_get();
	uint64_t                        until = 0u;
	uint32_t                        passes;
	uint32_t                        events;
	uint16_t                        dev = 0u;

	api_long_match();
	open_and_acquire_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE,
				       &dev);
	run_housekeeping();
	(void)api_settled_wait(&until);

	passes = st->housekeeps;
	events = st->wakes_event;
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_acknowledge_message_tx(CH, 8u, cmd));
	assert_resumed_at_once(passes, events, "a held acknowledged command");

	/* Its expiry is now something the thread will wake for. */
	zassert_true(radiant_ant_test_wait(&until) != RADIANT_ANT_TEST_WAIT_IDLE &&
			     until <= radiant_radio_now() +
					      3u * (uint64_t)PERIOD_US,
		     "the thread sleeps past the command's deadline");
	end_of_test();
}

/*
 * test_a_wedged_reply_is_recovered_by_housekeeping, with the deadline doing
 * the work instead of rung passes: the thread computes the watchdog's
 * instant, the test moves the radio clock to it and then lets real time run
 * out the wait, so the pass that recovers it is a deadline wake.
 */
ZTEST(api, test_a_wedged_reply_is_recovered_through_the_deadline_wait)
{
	const struct radiant_api_stats *st = radiant_api_stats_get();
	uint8_t                         frame[AIR_LEN];
	radiant_time_t                  t_tx;
	radiant_time_t                  now;
	uint64_t                        until = 0u;
	uint32_t                        deadlines;
	/* The counters run for the suite, not the case. */
	const uint32_t                  fired = st->xfer_watchdogs;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	host_writes_broadcast();
	t_tx = run_one_master_slot();
	(void)build_peer_frame(frame, RADIANT_CTRL_BURST_LAST_SEQ0, peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US,
					   frame, AIR_LEN));
	fake_radio_advance_past_frame(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US);
	zassert_equal(RADIANT_RADIO_OK_RC, radiant_sched_cancel(CH));
	zassert_false(radiant_sched_pending(CH), "setup: the wedge is not set up");

	/* The first observation starts the watchdog and sets the deadline. */
	now = radiant_radio_now();
	zassert_equal(RADIANT_ANT_TEST_WAIT_DEADLINE, api_settled_wait(&until),
		      "a wedged transfer did not give the thread a deadline");
	zassert_equal(now + (uint64_t)RADIANT_API_XFER_WATCHDOG_MS * 1000u, until,
		      "the deadline is not the watchdog's instant");
	zassert_equal(fired, st->xfer_watchdogs, "the watchdog fired at once");

	deadlines = st->wakes_deadline;
	fake_radio_advance(until - now);
	k_sleep(K_MSEC(RADIANT_API_XFER_WATCHDOG_MS + 5u));

	zassert_equal(fired + 1u, st->xfer_watchdogs,
		      "the deadline wake did not recover the wedged transfer");
	zassert_true(st->wakes_deadline > deadlines,
		     "the recovering pass was not a deadline wake");
	end_of_test();
}

/*
 * A channel the search timeout closes parks in CLOSING until its sweep
 * chunk's terminal arrives. That terminal is lost here (withheld past the
 * scheduler's stale bound), and the scheduler's ARMED_STALE pass is what
 * reclaims it - a pass only the tick makes, so CLOSING keeps the thread on
 * the tick.
 */
ZTEST(api, test_a_closing_channel_with_a_lost_terminal_is_still_recovered)
{
	const struct fake_radio_arm *w;
	radiant_time_t               deadline;
	uint64_t                     until = 0u;
	const uint32_t               stale = radiant_sched_stats_get()->armed_stale;
	const struct radiant_api_stats *st = radiant_api_stats_get();
	uint32_t                        ticks;
	uint32_t                        events;

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_network_address_set(0u, ant_plus_key));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
					  (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY,
					  0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_id_set(CH, 0u, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_period_set(CH, RADIANT_CHANNEL_PERIOD_ANT_PLUS));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_radio_freq_set(CH, RF_INDEX));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_search_timeout_set(CH, 1u));
	fake_radio_set_rx_terminal_delay_us(10u * RADIANT_SCHED_ARMED_STALE_US);
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_open(CH));
	w = fake_radio_last_arm();
	zassert_not_null(w, "setup: no sweep chunk armed");

	/* The tick's half of api_housekeep(): the search times out mid-chunk. */
	deadline = radiant_channel_search_deadline(CH);
	zassert_equal(1u, radiant_channel_tick(deadline),
		      "setup: the tick did not time the channel out");
	zassert_equal(RADIANT_CH_STATE_CLOSING, radiant_channel_state_get(CH),
		      "setup: the channel did not park in CLOSING");
	zassert_equal(RADIANT_ANT_TEST_WAIT_TICK, api_settled_wait(&until),
		      "a CLOSING channel took the thread off the tick");

	/* The chunk's end passes and its terminal does not come. Nothing rings:
	 * the tick that api_settled_wait()'s pass chose must run out by itself
	 * (the kernel clock runs while the radio clock stands still). */
	fake_radio_advance_to(w->t_close + RADIANT_SCHED_ARMED_STALE_US + 1000u);
	zassert_equal(RADIANT_CH_STATE_CLOSING, radiant_channel_state_get(CH),
		      "setup: the withheld terminal arrived anyway");
	ticks = st->wakes_tick;
	events = st->wakes_event;
	/* Half a tick, so the kernel's tick granularity (api_settled_wait()'s
	 * 1 ms sleep rounds up to one) cannot carry it to the tick itself. */
	k_sleep(K_MSEC(RADIANT_API_HOUSEKEEP_MS / 2u));
	zassert_equal(stale, radiant_sched_stats_get()->armed_stale,
		      "setup: a pass ran before the tick was due");
	zassert_equal(ticks, st->wakes_tick, "setup: the tick ran early");
	zassert_equal(events, st->wakes_event, "setup: the doorbell rang");
	k_sleep(K_MSEC(RADIANT_API_HOUSEKEEP_MS));
	drain();

	zassert_true(st->wakes_tick > ticks, "no tick ran out");
	zassert_equal(stale + 1u, radiant_sched_stats_get()->armed_stale,
		      "the tick did not reclaim the lost terminal");
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_CHANNEL_CLOSED),
		      "the CLOSING channel never closed");

	fake_radio_restore_delays();
	fake_radio_advance(20u * RADIANT_SCHED_ARMED_STALE_US);
	drain();
	end_of_test();
}

/* The scheduler's half of the same rule: a request it holds unarmed after a
 * refused arm (EBUSY) is retried only by a pass, so the thread ticks, and the
 * tick running out - no doorbell - is what arms it. */
ZTEST(api, test_a_refused_arm_keeps_the_thread_on_the_tick_until_it_arms)
{
	const struct radiant_api_stats *st = radiant_api_stats_get();
	uint64_t                        until = 0u;
	uint32_t                        ticks;
	uint32_t                        events;

	radiant_time_t t_tx;

	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	host_writes_broadcast();
	t_tx = run_one_master_slot();
	/* Refused however many passes run before the tick: the post from the
	 * turnaround's close, the write's own and the one its doorbell makes. */
	fake_radio_force_arm_repeat(RADIANT_RADIO_EBUSY, UINT32_MAX);
	fake_radio_advance_past_close(t_tx + RADIANT_TRANSFER_SLOT_REPLY_US +
				      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
	host_writes_broadcast();
	zassert_true(radiant_sched_pending(CH), "setup: the slot was not kept");
	zassert_equal(0u, radiant_sched_recheck_at(),
		      "setup: the refused request was armed anyway");
	/* A pass run now, with the request still refused, chooses the tick. */
	zassert_equal(RADIANT_ANT_TEST_WAIT_TICK, api_settled_wait(&until),
		      "a refused slot took the thread off the tick");
	zassert_equal(0u, radiant_sched_recheck_at(),
		      "setup: the kicked pass armed the refused request");

	/* The radio stops refusing, and nothing rings: only the tick can
	 * retry it. The radio clock stands still; the kernel's runs. */
	fake_radio_force_arm_repeat(RADIANT_RADIO_OK_RC, 0u);
	ticks = st->wakes_tick;
	events = st->wakes_event;
	k_sleep(K_MSEC(RADIANT_API_HOUSEKEEP_MS + 10u));
	zassert_true(st->wakes_tick > ticks, "no tick ran out in %u ms",
		     (unsigned int)(RADIANT_API_HOUSEKEEP_MS + 10u));
	zassert_equal(events, st->wakes_event,
		      "setup: a doorbell, not the tick, made the pass");
	zassert_not_equal(0u, radiant_sched_recheck_at(),
			  "the tick's pass did not retry the kept request");
	zassert_equal(RADIANT_ANT_TEST_WAIT_DEADLINE, radiant_ant_test_wait(&until),
		      "an armed master did not return the thread to its deadline");
	(void)run_one_master_slot();
	end_of_test();
}

/*
 * Shared channels, MP Rev 5.1 sec 5.6 / sec 8.2 (bike lights 0x24 run one). A
 * shared slave (0x20) takes its address from the first one or two bytes of its
 * host's writes; the transmission type's bits 1:0 give the width (10: one
 * byte, otherwise two). It releases a master frame only when the address is
 * its own or 0, and answers in the reverse window only when it is its own.
 * A frame for another slave still syncs the channel.
 */
#define SHARED_TT_1B 0x06u /* bits 1:0 = 10, as the bike lights 0x24 channel */
#define SHARED_TT_2B 0x07u /* bits 1:0 = 11 */

static void open_and_acquire_shared_slave(uint8_t trans_type, uint16_t *out_dev)
{
	const struct fake_radio_arm *w;
	uint8_t                      frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t                      len;
	uint16_t                     number;

	open_wildcard_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SHARED_SLAVE);
	w = armed_search_window();
	number = (uint16_t)(0x0500u | (w->filters[0].wild_last
					       ? 0u : w->filters[0].addr[2]));
	/* peer_payload starts C0 00: another slave's address at either width,
	 * so the acquiring frame is not released (checked by the callers that
	 * care). */
	len = fake_radio_build_ant_frame(frame, number, 0x0Bu, trans_type,
					 peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(w->t_open + 1000u, frame, len));
	fake_radio_advance_past_close(w->t_close);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH),
		      "setup: the shared slave did not acquire");
	*out_dev = number;
	run_housekeeping();
}

/* One clean master frame in the current tracked window with this payload. */
static radiant_time_t air_shared(uint16_t dev, uint8_t ctrl, uint8_t trans_type,
				 const uint8_t payload[8])
{
	const struct fake_radio_arm *w;
	uint8_t                      frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t                      len;
	radiant_time_t               t;
	radiant_time_t               until;

	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	w = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(w, "setup: no tracked window armed");
	zassert_false(w->terminated, "setup: the tracked window had already ended");

	len = fake_radio_build_ant_frame(frame, dev, 0x0Bu, trans_type, payload);
	frame[6] = ctrl;
	t = w->t_open + ((w->t_close - w->t_open) / 4u);
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_air_frame(t, frame, len));

	until = t + RADIANT_TRANSFER_SLOT_REPLY_US + 1000u;
	if (until < w->t_close + 1000u) {
		until = w->t_close + 1000u;
	}
	fake_radio_advance_to(until);
	drain();
	return t;
}

static void shared_host_write(uint8_t a0, uint8_t a1)
{
	uint8_t buf[8] = { a0, a1, 0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u };

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_broadcast_message_tx(CH, 8u, buf));
	drain();
}

static void shared_clear_log(void)
{
	memset(msglog, 0, sizeof(msglog));
	n_msg = 0u;
}

/* Two-byte address: another slave's frame is synced on but neither released
 * nor answered; address 0 is released and not answered; its own address is
 * released and answered with the pending write. Ordered so the write stays
 * pending until the control. */
ZTEST(api, test_shared_slave_two_byte_address_filter_and_reply_gate)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	static const uint8_t other[8] = { 0x02u, 0x02u, 1, 2, 3, 4, 5, 6 };
	static const uint8_t low_same[8] = { 0x02u, 0x00u, 1, 2, 3, 4, 5, 6 };
	static const uint8_t all[8] = { 0x00u, 0x00u, 1, 2, 3, 4, 5, 6 };
	static const uint8_t mine[8] = { 0x02u, 0x01u, 1, 2, 3, 4, 5, 6 };
	uint16_t       dev;
	uint32_t       sent;
	uint32_t       others;
	radiant_time_t t;

	api_long_match();
	open_and_acquire_shared_slave(SHARED_TT_2B, &dev);
	shared_host_write(0x02u, 0x01u); /* address 0x0102 */
	shared_clear_log();
	sent = count_tx_with_ctrl(RADIANT_CTRL_SLAVE_BROADCAST);
	others = s->shared_rx_other;

	t = air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_2B, other);
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "another slave's frame reached the host");
	zassert_equal(sent, count_tx_with_ctrl(RADIANT_CTRL_SLAVE_BROADCAST),
		      "another slave's frame opened this slave's reverse window");
	zassert_equal(t + PERIOD_US, radiant_channel_next_slot(CH),
		      "another slave's frame did not sync the channel");
	zassert_equal(others + 1u, s->shared_rx_other);

	/* Matching low byte only: a two-byte address compares both. */
	(void)air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_2B, low_same);
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "a two-byte address matched on its low byte alone");
	zassert_equal(others + 2u, s->shared_rx_other);

	(void)air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_2B, all);
	zassert_equal(1u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "a frame for all slaves was not released");
	zassert_equal(sent, count_tx_with_ctrl(RADIANT_CTRL_SLAVE_BROADCAST),
		      "a frame for all slaves was answered (sec 5.6: none may)");

	(void)air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_2B, mine);
	zassert_equal(2u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "control: its own frame was not released");
	zassert_equal(sent + 1u, count_tx_with_ctrl(RADIANT_CTRL_SLAVE_BROADCAST),
		      "control: its own frame did not send the pending write");
	zassert_equal(others + 2u, s->shared_rx_other);

	end_of_test();
}

/* One-byte address (bits 1:0 = 10): only byte 0 is the address, so byte 1 is
 * data and does not take part in the match. The acquiring frame (C0 ...) was
 * another slave's and stayed with the radio. */
ZTEST(api, test_shared_slave_one_byte_address_ignores_byte_one)
{
	static const uint8_t mine[8] = { 0x05u, 0x99u, 1, 2, 3, 4, 5, 6 };
	static const uint8_t other[8] = { 0x06u, 0xAAu, 1, 2, 3, 4, 5, 6 };
	static const uint8_t all[8] = { 0x00u, 0x77u, 1, 2, 3, 4, 5, 6 };
	uint16_t dev;
	uint32_t sent;

	api_long_match();
	shared_clear_log();
	open_and_acquire_shared_slave(SHARED_TT_1B, &dev);
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "the acquiring frame for another slave reached the host");
	shared_host_write(0x05u, 0xAAu);
	shared_clear_log();
	sent = count_tx_with_ctrl(RADIANT_CTRL_SLAVE_BROADCAST);

	(void)air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_1B, other);
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "another slave's one-byte address was released");

	(void)air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_1B, all);
	zassert_equal(1u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "address 0 with data in byte 1 was not taken as all slaves");
	zassert_equal(sent, count_tx_with_ctrl(RADIANT_CTRL_SLAVE_BROADCAST));

	(void)air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_1B, mine);
	zassert_equal(2u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "its own one-byte address was not released");
	zassert_equal(sent + 1u, count_tx_with_ctrl(RADIANT_CTRL_SLAVE_BROADCAST),
		      "its own one-byte address did not open the reverse window");

	end_of_test();
}

/* Before the host's first write the slave has no address: only address 0
 * gets through (sec 8.2 p.47, the write is what configures it). */
ZTEST(api, test_shared_slave_without_an_address_hears_only_address_zero)
{
	static const uint8_t addressed[8] = { 0x01u, 0x00u, 1, 2, 3, 4, 5, 6 };
	static const uint8_t all[8] = { 0x00u, 0x00u, 1, 2, 3, 4, 5, 6 };
	uint16_t dev;

	api_long_match();
	open_and_acquire_shared_slave(SHARED_TT_2B, &dev);
	shared_clear_log();

	(void)air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_2B, addressed);
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID),
		      "a slave with no address took an addressed frame");
	(void)air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_2B, all);
	zassert_equal(1u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID));

	end_of_test();
}

/* A master's acknowledged data: for another slave, neither acknowledged nor
 * delivered; for all slaves, delivered and not acknowledged (sec 5.6 p.27);
 * for this slave, both. */
ZTEST(api, test_shared_slave_acknowledges_only_its_own_acknowledged_data)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	static const uint8_t other[8] = { 0x07u, 0x00u, 1, 2, 3, 4, 5, 6 };
	static const uint8_t all[8] = { 0x00u, 0x00u, 1, 2, 3, 4, 5, 6 };
	static const uint8_t mine[8] = { 0x03u, 0x00u, 1, 2, 3, 4, 5, 6 };
	uint8_t  ack = radiant_transfer_reply_ctrl(RADIANT_CTRL_ACK_DATA_OPEN);
	uint16_t dev;
	uint32_t acks;
	uint32_t to_all;

	api_long_match();
	open_and_acquire_shared_slave(SHARED_TT_2B, &dev);
	shared_host_write(0x03u, 0x00u);
	/* Let the pending write go, so no slave broadcast competes below. */
	(void)air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_2B, mine);
	shared_clear_log();
	acks = count_tx_with_ctrl(ack);
	to_all = s->shared_ack_to_all;

	(void)air_shared(dev, RADIANT_CTRL_ACK_DATA_OPEN, SHARED_TT_2B, other);
	zassert_equal(acks, count_tx_with_ctrl(ack),
		      "another slave's acknowledged data was acknowledged");
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "another slave's acknowledged data was delivered");

	(void)air_shared(dev, RADIANT_CTRL_ACK_DATA_OPEN, SHARED_TT_2B, all);
	zassert_equal(acks, count_tx_with_ctrl(ack),
		      "acknowledged data for all slaves was acknowledged");
	zassert_equal(1u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "acknowledged data for all slaves was not delivered");
	zassert_equal(to_all + 1u, s->shared_ack_to_all);

	(void)air_shared(dev, RADIANT_CTRL_ACK_DATA_OPEN, SHARED_TT_2B, mine);
	zassert_equal(acks + 1u, count_tx_with_ctrl(ack),
		      "control: its own acknowledged data was not acknowledged");
	zassert_equal(2u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "control: its own acknowledged data was not delivered");

	end_of_test();
}

/* A burst for another slave: packet 0 carries the address and is refused,
 * and the continuations, which carry none, are dropped with it rather than
 * taken as the start of something this slave accepted. */
ZTEST(api, test_shared_slave_drops_a_burst_for_another_slave_whole)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	static const uint8_t first[8] = { 0x09u, 0x00u, 1, 2, 3, 4, 5, 6 };
	static const uint8_t middle[8] = { 0xA1u, 0xA2u, 1, 2, 3, 4, 5, 6 };
	static const uint8_t last[8] = { 0x09u, 0x00u, 9, 9, 9, 9, 9, 9 };
	uint8_t  ack0 = radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0);
	uint16_t dev;
	uint32_t others;
	uint32_t acks;

	api_long_match();
	open_and_acquire_shared_slave(SHARED_TT_2B, &dev);
	shared_host_write(0x03u, 0x00u);
	shared_clear_log();
	others = s->shared_rx_other;
	acks = count_tx_with_ctrl(ack0);

	(void)air_shared(dev, RADIANT_CTRL_BURST_OPEN_SEQ0, SHARED_TT_2B, first);
	zassert_equal(acks, count_tx_with_ctrl(ack0),
		      "packet 0 of another slave's burst was acknowledged");
	(void)air_shared(dev, RADIANT_CTRL_BURST_SEQ1, SHARED_TT_2B, middle);
	(void)air_shared(dev, RADIANT_CTRL_BURST_LAST_SEQ0, SHARED_TT_2B, last);

	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID),
		      "a packet of another slave's burst was delivered");
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "the last packet of another slave's burst came up as "
		      "acknowledged data");
	zassert_equal(others + 3u, s->shared_rx_other);

	end_of_test();
}

/* A held acknowledged write goes only in the reverse window of a frame
 * carrying this slave's address: a frame for another slave or for all
 * leaves it pending. The slave's in-slot acknowledged data is 0xA2. */
ZTEST(api, test_shared_slave_holds_its_acknowledged_write_until_addressed)
{
	static const uint8_t other[8] = { 0x08u, 0x00u, 1, 2, 3, 4, 5, 6 };
	static const uint8_t all[8] = { 0x00u, 0x00u, 1, 2, 3, 4, 5, 6 };
	static const uint8_t mine[8] = { 0x04u, 0x00u, 1, 2, 3, 4, 5, 6 };
	uint8_t  cmd[8] = { 0x04u, 0x00u, 0xC1u, 0xC2u, 0xC3u, 0xC4u, 0xC5u, 0xC6u };
	uint16_t dev;
	uint32_t sent;

	api_long_match();
	open_and_acquire_shared_slave(SHARED_TT_2B, &dev);
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_acknowledge_message_tx(CH, 8u, cmd));
	drain();
	sent = count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0);

	(void)air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_2B, other);
	(void)air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_2B, all);
	zassert_equal(sent, count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0),
		      "the held write went out in a window not addressed to it");

	(void)air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_2B, mine);
	zassert_equal(sent + 1u, count_tx_with_ctrl(RADIANT_CTRL_BURST_LAST_SEQ0),
		      "control: its own frame did not send the held write");

	end_of_test();
}

/* A shared slave refuses to originate a burst (the engine cannot hold packet
 * 0 for its own address), and its status byte reports type 0x20. */
ZTEST(api, test_shared_slave_refuses_bursts_and_reports_its_type)
{
	uint8_t  blk[8] = { 0x01u, 0x00u, 1, 2, 3, 4, 5, 6 };
	uint8_t  status = 0u;
	uint16_t dev;

	api_long_match();
	open_and_acquire_shared_slave(SHARED_TT_2B, &dev);
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE,
		      radiant_ant_burst_tx(CH, 8u, blk,
					   RADIANT_ANT_BURST_SEGMENT_START |
						   RADIANT_ANT_BURST_SEGMENT_END));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_status_get(CH, &status));
	zassert_equal((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SHARED_SLAVE,
		      (uint8_t)(status & 0xF0u));
	end_of_test();
}

/* An assigned shared master reports type 0x30 in its status byte. */
ZTEST(api, test_shared_master_status_reports_its_type)
{
	uint8_t status = 0u;

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_assign(CH,
			(uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SHARED_MASTER, 0u, 0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_status_get(CH, &status));
	zassert_equal((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SHARED_MASTER,
		      (uint8_t)(status & 0xF0u));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_channel_unassign(CH));
	api_assert_no_viol();
}

/* Review 2026-12-11: a slot opener for another slave arriving while this
 * slave is inside a burst it accepted is still not its own: not acknowledged
 * and not delivered. */
ZTEST(api, test_shared_slave_mid_burst_opener_for_another_slave_is_refused)
{
	static const uint8_t mine0[8] = { 0x03u, 0x00u, 1, 2, 3, 4, 5, 6 };
	static const uint8_t other[8] = { 0x05u, 0x00u, 7, 7, 7, 7, 7, 7 };
	uint8_t  ack0 = radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0);
	uint8_t  ackd = radiant_transfer_reply_ctrl(RADIANT_CTRL_ACK_DATA_OPEN);
	uint16_t dev;
	uint32_t acks0;
	uint32_t acksd;

	api_long_match();
	open_and_acquire_shared_slave(SHARED_TT_2B, &dev);
	shared_host_write(0x03u, 0x00u);
	(void)air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_2B, mine0);
	shared_clear_log();
	acks0 = count_tx_with_ctrl(ack0);
	acksd = count_tx_with_ctrl(ackd);

	(void)air_shared(dev, RADIANT_CTRL_BURST_OPEN_SEQ0, SHARED_TT_2B, mine0);
	zassert_equal(acks0 + 1u, count_tx_with_ctrl(ack0),
		      "setup: packet 0 of its own burst was not acknowledged");
	(void)air_shared(dev, RADIANT_CTRL_ACK_DATA_OPEN, SHARED_TT_2B, other);
	zassert_equal(acksd, count_tx_with_ctrl(ackd),
		      "an opener for another slave was acknowledged mid-burst");
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "an opener for another slave was delivered mid-burst");

	end_of_test();
}

/* Every transmit the radio accepted, whatever its control byte. */
static uint32_t count_tx_all(void)
{
	uint32_t n = fake_radio_arm_count();
	uint32_t found = 0u;
	uint32_t i;

	for (i = 0u; i < n; i++) {
		const struct fake_radio_arm *a = fake_radio_arm(i);

		if (a != NULL && a->kind == FAKE_RADIO_ARM_TX &&
		    a->rc == RADIANT_RADIO_OK_RC) {
			found++;
		}
	}
	return found;
}

/* Review 2026-12-11 (2): the test above counts acknowledgements of the
 * opener's own kind, so it missed what the WAIT_NEXT path did with it. 0xAA
 * is BURST_LAST with the burst's sequence bit 0, so the engine took the
 * other slave's opener for a duplicate of packet 0 and replayed packet 0's
 * acknowledgement. Nothing may be transmitted for it. */
ZTEST(api, test_shared_slave_mid_burst_foreign_opener_replays_no_ack)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	static const uint8_t mine0[8] = { 0x03u, 0x00u, 1, 2, 3, 4, 5, 6 };
	static const uint8_t other[8] = { 0x05u, 0x00u, 7, 7, 7, 7, 7, 7 };
	uint8_t  ack0 = radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0);
	uint16_t dev;
	uint32_t acks0;
	uint32_t sent;
	uint32_t others;

	api_long_match();
	open_and_acquire_shared_slave(SHARED_TT_2B, &dev);
	shared_host_write(0x03u, 0x00u);
	(void)air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_2B, mine0);
	acks0 = count_tx_with_ctrl(ack0);

	(void)air_shared(dev, RADIANT_CTRL_BURST_OPEN_SEQ0, SHARED_TT_2B, mine0);
	zassert_equal(acks0 + 1u, count_tx_with_ctrl(ack0),
		      "setup: packet 0 of its own burst was not acknowledged");
	sent = count_tx_all();
	others = s->shared_rx_other;

	(void)air_shared(dev, RADIANT_CTRL_ACK_DATA_OPEN, SHARED_TT_2B, other);
	zassert_equal(acks0 + 1u, count_tx_with_ctrl(ack0),
		      "packet 0's acknowledgement was replayed for another "
		      "slave's opener");
	zassert_equal(sent, count_tx_all(),
		      "something was transmitted for another slave's opener");
	zassert_equal(others + 1u, s->shared_rx_other,
		      "the other slave's opener was not counted as filtered");

	end_of_test();
}

/* A burst continuation packet in the open continuation window, advancing only
 * past its acknowledgement (REPLY_US), so the next window is still ahead:
 * air_shared()'s longer advance would let it close empty. */
static void air_shared_next(uint16_t dev, uint8_t ctrl, uint8_t trans_type,
			    const uint8_t payload[8])
{
	const struct fake_radio_arm *w;
	uint8_t                      frame[FAKE_RADIO_AIR_FRAME_MAX];
	uint8_t                      len;
	radiant_time_t               t;

	w = last_arm_of(FAKE_RADIO_ARM_RX);
	zassert_not_null(w, "setup: no continuation window armed");
	zassert_false(w->terminated, "setup: the continuation window had ended");
	len = fake_radio_build_ant_frame(frame, dev, 0x0Bu, trans_type, payload);
	frame[6] = ctrl;
	t = w->t_open + ((w->t_close - w->t_open) / 2u);
	zassert_equal(RADIANT_RADIO_OK_RC, fake_radio_air_frame(t, frame, len));
	fake_radio_advance_to(t + RADIANT_TRANSFER_REPLY_US + 300u);
	drain();
}

/* The same window after packet 1 (sequence bit 1): another slave's 0x8A,
 * sequence bit 0, was taken for the burst's next packet, acknowledged and
 * released to this slave's host as burst data. */
ZTEST(api, test_shared_slave_mid_burst_foreign_opener_is_no_continuation)
{
	static const uint8_t mine0[8] = { 0x03u, 0x00u, 1, 2, 3, 4, 5, 6 };
	static const uint8_t other[8] = { 0x05u, 0x00u, 7, 7, 7, 7, 7, 7 };
	uint8_t  ack0 = radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0);
	static const uint8_t mine1[8] = { 8, 8, 8, 8, 8, 8, 8, 8 };
	uint8_t  ack1 = radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_SEQ1);
	uint32_t acks1;
	uint16_t dev;
	uint32_t acks0;
	uint32_t sent;

	api_long_match();
	open_and_acquire_shared_slave(SHARED_TT_2B, &dev);
	shared_host_write(0x03u, 0x00u);
	(void)air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_2B, mine0);
	acks0 = count_tx_with_ctrl(ack0);
	acks1 = count_tx_with_ctrl(ack1);

	(void)air_shared(dev, RADIANT_CTRL_BURST_OPEN_SEQ0, SHARED_TT_2B, mine0);
	zassert_equal(acks0 + 1u, count_tx_with_ctrl(ack0),
		      "setup: packet 0 of its own burst was not acknowledged");
	air_shared_next(dev, RADIANT_CTRL_BURST_SEQ1, SHARED_TT_2B, mine1);
	zassert_equal(acks1 + 1u, count_tx_with_ctrl(ack1),
		      "setup: packet 1 of its own burst was not acknowledged");
	shared_clear_log();
	sent = count_tx_all();

	(void)air_shared(dev, RADIANT_CTRL_BURST_OPEN_SEQ0, SHARED_TT_2B, other);
	zassert_equal(sent, count_tx_all(),
		      "another slave's opener was acknowledged as the next "
		      "packet");
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID),
		      "another slave's opener was delivered as burst data");
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "another slave's opener was delivered");

	end_of_test();
}

#if defined(CONFIG_RADIANT_ANT_ANSWER_FILTER)
/* ---------------------------------------------------------------------------
 * radiant_ant_answer_filter_set() (owner ruling 111). The filter here takes a
 * message whose first byte is 0x20, as a front gear changer takes a command
 * and leaves the rear's answers (0x21) to the lever.
 * ---------------------------------------------------------------------------
 */
static const uint8_t flt_mine[8] = { 0x20u, 0x01u, 1, 2, 3, 4, 5, 6 };
static const uint8_t flt_next[8] = { 0x21u, 8, 8, 8, 8, 8, 8, 8 };
static const uint8_t flt_other[8] = { 0x21u, 0x15u, 7, 7, 7, 7, 7, 7 };
static uint32_t flt_asked;

static bool flt_takes(void *ctx, uint8_t channel, const uint8_t payload[8])
{
	zassert_equal_ptr(ctx, &flt_asked);
	zassert_equal(CH, channel);
	flt_asked++;
	return payload[0] == 0x20u;
}

static void flt_set(radiant_ant_answer_filter_fn fn)
{
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_answer_filter_set(CH, fn, &flt_asked));
}

/* A slave that tracks, found by a broadcast. */
static uint16_t flt_tracking(void)
{
	uint16_t dev;

	open_and_acquire_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE, &dev);
	run_housekeeping();
	shared_clear_log();
	return dev;
}

static uint32_t flt_delivered(void)
{
	return count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID) +
	       count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID);
}

ZTEST(api, test_answer_filter_leaves_another_slaves_messages_alone)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	uint8_t        ack0 = radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0);
	uint16_t       dev;
	uint32_t       sent;
	uint32_t       left;
	radiant_time_t t;

	api_long_match();
	dev = flt_tracking();
	flt_set(flt_takes);
	sent = count_tx_all();
	left = s->answer_filtered;

	t = air_shared(dev, RADIANT_CTRL_BURST_OPEN_SEQ0, 5u, flt_other);
	zassert_equal(t + PERIOD_US, radiant_channel_next_slot(CH),
		      "a message for another slave did not sync the channel");
	(void)air_shared(dev, RADIANT_CTRL_ACK_DATA_OPEN, 5u, flt_other);
	/* The middle of a burst not accepted, though its data looks like ours. */
	(void)air_shared(dev, RADIANT_CTRL_BURST_SEQ1, 5u, flt_mine);
	zassert_equal(sent, count_tx_all(), "it was acknowledged");
	zassert_equal(0u, flt_delivered(), "it was delivered");
	zassert_equal(left + 3u, s->answer_filtered);
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));

	/* Its own burst, whole; the later packets are not asked about. */
	(void)air_shared(dev, RADIANT_CTRL_BURST_OPEN_SEQ0, 5u, flt_mine);
	zassert_equal(1u, count_tx_with_ctrl(ack0));
	flt_asked = 0u;
	air_shared_next(dev, RADIANT_CTRL_BURST_SEQ1, 5u, flt_next);
	zassert_equal(1u, count_tx_with_ctrl(
				  radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_SEQ1)));
	zassert_equal(2u, count_msgs((uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID));
	zassert_equal(0u, flt_asked);

	flt_set(NULL);
	end_of_test();
}

/* No filter, or the filter of another channel: everything is answered. */
ZTEST(api, test_answer_filter_none_answers_everything)
{
	uint8_t  ack0 = radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0);
	uint16_t dev;

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE,
		      radiant_ant_answer_filter_set(RADIANT_CHANNEL_COUNT, flt_takes, NULL));
	api_long_match();
	dev = flt_tracking();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_answer_filter_set(CH + 1u, flt_takes, &flt_asked));
	(void)air_shared(dev, RADIANT_CTRL_BURST_OPEN_SEQ0, 5u, flt_other);
	zassert_equal(1u, count_tx_with_ctrl(ack0));
	zassert_equal(1u, flt_delivered());
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_answer_filter_set(CH + 1u, NULL, NULL));
	end_of_test();
}

/* Found by a message for another slave: the channel follows the master and
 * says nothing. */
ZTEST(api, test_answer_filter_acquires_without_answering)
{
	uint16_t       dev;
	uint32_t       sent;
	radiant_time_t t;

	open_wildcard_slave_of_type((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE);
	flt_set(flt_takes);     /* it takes 0x20; peer_payload is not one */
	zassert_not_equal(0x20u, peer_payload[0]);
	sent = count_tx_all();
	t = air_acquiring(RADIANT_CTRL_BURST_OPEN_SEQ0, &dev);
	fake_radio_advance_to(t + RADIANT_TRANSFER_OPENER_REPLY_US + 1000u);
	drain();
	zassert_equal(RADIANT_CH_STATE_TRACKING, radiant_channel_state_get(CH));
	zassert_equal(t + PERIOD_US, radiant_channel_next_slot(CH));
	zassert_equal(sent, count_tx_all(), "it was acknowledged");
	zassert_equal(0u, flt_delivered(), "it was delivered");
	flt_set(NULL);
	end_of_test();
}

/* A burst accepted and broken off, then a message for another slave in its
 * window: not taken for a repeat of packet 0, whose acknowledgement would go
 * out again. */
ZTEST(api, test_answer_filter_holds_inside_an_accepted_burst)
{
	uint16_t dev;
	uint32_t sent;

	api_long_match();
	dev = flt_tracking();
	flt_set(flt_takes);
	(void)air_shared(dev, RADIANT_CTRL_BURST_OPEN_SEQ0, 5u, flt_mine);
	zassert_equal(1u, flt_delivered());
	sent = count_tx_all();
	(void)air_shared(dev, RADIANT_CTRL_BURST_OPEN_SEQ0, 5u, flt_other);
	zassert_equal(sent, count_tx_all(), "it was acknowledged");
	zassert_equal(1u, flt_delivered(), "it was delivered");
	zassert_equal(1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TRANSFER_RX_FAILED));
	flt_set(NULL);
	end_of_test();
}
#endif /* CONFIG_RADIANT_ANT_ANSWER_FILTER */

/* Review 2026-12-12: a frame on the same address bytes but another
 * transmission type is another sensor's. Heard in the continuation window as
 * an opener for another slave, it ended the accepted burst before anything
 * checked its type, so the real sender's next packet went unacknowledged.
 * Ignored, it leaves the window as if empty: the engine repeats packet 0's
 * acknowledgement, as for a lost packet, and the sender retries into the
 * window after it. */
ZTEST(api, test_shared_slave_mid_burst_other_ttype_keeps_burst)
{
	const struct radiant_api_stats *s = radiant_api_stats_get();
	static const uint8_t mine0[8] = { 0x03u, 0x00u, 1, 2, 3, 4, 5, 6 };
	static const uint8_t other[8] = { 0x05u, 0x00u, 7, 7, 7, 7, 7, 7 };
	static const uint8_t mine1[8] = { 8, 8, 8, 8, 8, 8, 8, 8 };
	uint8_t  ack0 = radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_OPEN_SEQ0);
	uint8_t  ack1 = radiant_transfer_reply_ctrl(RADIANT_CTRL_BURST_SEQ1);
	uint8_t  ackd = radiant_transfer_reply_ctrl(RADIANT_CTRL_ACK_DATA_OPEN);
	uint16_t dev;
	uint32_t acks0;
	uint32_t acks1;
	uint32_t acksd;
	uint32_t foreign;

	api_long_match();
	open_and_acquire_shared_slave(SHARED_TT_2B, &dev);
	shared_host_write(0x03u, 0x00u);
	(void)air_shared(dev, RADIANT_CTRL_BROADCAST, SHARED_TT_2B, mine0);
	acks0 = count_tx_with_ctrl(ack0);
	acks1 = count_tx_with_ctrl(ack1);

	(void)air_shared(dev, RADIANT_CTRL_BURST_OPEN_SEQ0, SHARED_TT_2B, mine0);
	zassert_equal(acks0 + 1u, count_tx_with_ctrl(ack0),
		      "setup: packet 0 of its own burst was not acknowledged");
	acksd = count_tx_with_ctrl(ackd);
	foreign = s->rx_ttype_mismatch;

	air_shared_next(dev, RADIANT_CTRL_ACK_DATA_OPEN, SHARED_TT_1B, other);
	zassert_equal(acksd, count_tx_with_ctrl(ackd),
		      "another sensor's opener was acknowledged");
	zassert_equal(foreign + 1u, s->rx_ttype_mismatch,
		      "another sensor's frame was not counted as foreign");

	/* The window after the repeated acknowledgement. */
	for (int i = 0; i < 40; i++) {
		const struct fake_radio_arm *w = last_arm_of(FAKE_RADIO_ARM_RX);

		if (w != NULL && !w->terminated) {
			break;
		}
		fake_radio_advance(250u);
		drain();
	}
	air_shared_next(dev, RADIANT_CTRL_BURST_SEQ1, SHARED_TT_2B, mine1);
	zassert_equal(acks1 + 1u, count_tx_with_ctrl(ack1),
		      "another sensor's frame ended the accepted burst");
	zassert_equal(0u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "another sensor's opener was delivered");

	end_of_test();
}

/* ---------------------------------------------------------------------------
 * A master that thins its slots (CONFIG_RADIANT_MASTER_STANDBY)
 * ---------------------------------------------------------------------------
 */

#define EVERY 4u

/* The broadcast armed and not yet sent, pumping for it if nothing is. */
static const struct fake_radio_arm *staged_broadcast(void)
{
	const struct fake_radio_arm *tx;

	drain();
	if (fake_radio_is_idle()) {
		run_housekeeping();
	}
	tx = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
	zassert_not_null(tx);
	zassert_false(tx->terminated, "no broadcast is staged");
	return tx;
}

/* Send the staged broadcast and close its turnaround. Returns its t_sync. */
static radiant_time_t send_staged(void)
{
	radiant_time_t t = staged_broadcast()->t_sync_at;

	fake_radio_advance_past_tx(t);
	fake_radio_advance_past_close(t + RADIANT_TRANSFER_SLOT_REPLY_US +
				      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
	return t;
}

/* Thinning leaves the slot already staged alone, then keeps every Nth slot of
 * the same grid: exact multiples of the period, with no step for a slave that
 * tracks at N periods. */
ZTEST(api, test_a_thinned_master_keeps_every_nth_slot_of_its_grid)
{
	radiant_time_t t0 = master_with_next_slot_posted();
	uint32_t missed = radiant_api_stats_get()->slots_missed;

	zassert_ok(radiant_ant_master_slot_every_set(CH, EVERY));
	zassert_equal(t0 + PERIOD_US, send_staged(), "the staged slot moved");
	zassert_equal(t0 + (1u + EVERY) * PERIOD_US, send_staged());
	zassert_equal(t0 + (1u + 2u * EVERY) * PERIOD_US, send_staged());
	zassert_equal(missed, radiant_api_stats_get()->slots_missed,
		      "a slot left out on purpose was counted missed");
	end_of_test();
}

/* Back to every slot, asked for between two thinned slots: the transmit staged
 * for the far one is taken back and the next slot of the grid is used. */
ZTEST(api, test_a_thinned_master_wakes_at_the_next_grid_slot)
{
	radiant_time_t t0 = master_with_next_slot_posted();
	const struct fake_radio_arm *tx;
	uint32_t missed;

	zassert_ok(radiant_ant_master_slot_every_set(CH, EVERY));
	t0 = send_staged();
	zassert_equal(t0 + EVERY * PERIOD_US, staged_broadcast()->t_sync_at);
	missed = radiant_api_stats_get()->slots_missed;

	fake_radio_advance_to(t0 + PERIOD_US + PERIOD_US / 2u);
	drain();
	zassert_ok(radiant_ant_master_slot_every_set(CH, 1u));
	tx = staged_broadcast();
	zassert_equal(t0 + 2u * PERIOD_US, tx->t_sync_at,
		      "the master woke %d us after its last slot, not two periods",
		      (int)(tx->t_sync_at - t0));
	zassert_equal(t0 + 2u * PERIOD_US, send_staged());
	zassert_equal(t0 + 3u * PERIOD_US, send_staged());
	zassert_equal(missed, radiant_api_stats_get()->slots_missed);
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_CHANNEL_COLLISION),
		      "taking the staged slot back was reported as a collision");
	end_of_test();
}

#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
#include <radiant/radiant_fast_offset.h>

/* The fast-beacon offset end to end: each broadcast the scheduler stages goes
 * out at its slot of the pattern, and the master's turnaround window moves
 * with it (it is timed from the achieved t_sync). The slot staged when the
 * option is turned on becomes index 0. */
ZTEST(api, test_a_fast_offset_master_sends_and_listens_at_its_offsets)
{
	radiant_time_t t0 = master_with_next_slot_posted();
	uint32_t missed = radiant_api_stats_get()->slots_missed;

	zassert_ok(radiant_ant_fast_offset_set(CH, true));
	/* One cycle and a bit: the suite's message log holds 64. */
	for (uint32_t k = 0u; k < RADIANT_FAST_OFFSET_SLOTS + 3u; k++) {
		radiant_time_t want = t0 + (k + 1u) * PERIOD_US +
				      radiant_fast_offset_us(DEVNUM, TRANSTYPE,
							     (uint8_t)(k % RADIANT_FAST_OFFSET_SLOTS));
		radiant_time_t t = send_staged();
		const struct fake_radio_arm *turn = last_arm_of(FAKE_RADIO_ARM_RX);

		zassert_equal(want, t, "slot %u went out %lld us from its place", k,
			      (long long)((int64_t)t - (int64_t)want));
		zassert_not_null(turn);
		zassert_equal(t + RADIANT_TRANSFER_SLOT_REPLY_US - CONFIG_RADIANT_MASTER_REPLY_EARLY_US,
			      turn->t_open, "slot %u: the turnaround did not move with it", k);
	}
	zassert_equal(missed, radiant_api_stats_get()->slots_missed);
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE,
		      radiant_ant_fast_offset_set(RADIANT_CHANNEL_COUNT, true));
	end_of_test();
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE,
		      radiant_ant_fast_offset_set(CH + 1u, true), "an unassigned channel");
}
#endif

/* The press that wakes it. The host hears the command and asks for every slot
 * before the acknowledgement has gone out: the acknowledgement still goes out,
 * at its own instant, and the next slot is one period after the beacon the
 * command answered. A close and reopen here lost it (bench 2026-12-14). */
ZTEST(api, test_waking_a_thinned_master_keeps_the_acknowledgement)
{
	uint8_t frame[AIR_LEN];
	const struct fake_radio_arm *reply;
	radiant_time_t t;

	(void)master_with_next_slot_posted();
	zassert_ok(radiant_ant_master_slot_every_set(CH, EVERY));
	(void)send_staged();

	t = staged_broadcast()->t_sync_at;
	(void)build_peer_frame(frame, RADIANT_CTRL_BURST_LAST_SEQ0, peer_payload);
	zassert_equal(RADIANT_RADIO_OK_RC,
		      fake_radio_air_frame(t + RADIANT_TRANSFER_SLOT_REPLY_US,
					   frame, AIR_LEN));
	fake_radio_advance_past_tx(t);
	fake_radio_advance_to(t + RADIANT_TRANSFER_SLOT_REPLY_US + 600u);
	drain();
	zassert_equal(1u, count_msgs((uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID),
		      "setup: the command was not heard");
	reply = last_tx_with_ctrl(RADIANT_CTRL_ACK_LAST_SEQ1);
	zassert_true(reply == NULL || !reply->terminated,
		     "setup: the acknowledgement has already gone out");

	zassert_ok(radiant_ant_master_slot_every_set(CH, 1u));

	fake_radio_advance_past_tx(t + RADIANT_TRANSFER_SLOT_REPLY_US +
				   RADIANT_TRANSFER_REPLY_US);
	reply = last_tx_with_ctrl(RADIANT_CTRL_ACK_LAST_SEQ1);
	zassert_not_null(reply, "waking lost the acknowledgement");
	zassert_true(reply->terminated);
	zassert_equal(t + RADIANT_TRANSFER_SLOT_REPLY_US + RADIANT_TRANSFER_REPLY_US,
		      reply->t_sync_at);
	zassert_equal(t + PERIOD_US, staged_broadcast()->t_sync_at,
		      "the first fast slot is not one period after the beacon");
	zassert_equal(t + PERIOD_US, send_staged());
	end_of_test();
}

/* The same, while the beacon itself is on the air. It finishes: the slot clock
 * and the binding move together when it completes, so until then the due slot
 * is this one, too near to be pulled back. Its turnaround still runs, and the
 * next slot is one period on. */
ZTEST(api, test_waking_a_thinned_master_does_not_cut_the_beacon_on_the_air)
{
	const struct fake_radio_arm *tx;
	radiant_time_t t;
	uint32_t ends;

	(void)master_with_next_slot_posted();
	zassert_ok(radiant_ant_master_slot_every_set(CH, EVERY));
	(void)send_staged();

	tx = staged_broadcast();
	t = tx->t_sync_at;
	fake_radio_advance_to(t + 20u);
	zassert_false(tx->terminated, "setup: the beacon has already finished");
	ends = count_channel_events(CH, RADIANT_WIRE_EVENT_TX);

	zassert_ok(radiant_ant_master_slot_every_set(CH, 1u));
	zassert_false(tx->terminated, "waking cut the beacon short");

	fake_radio_advance_past_tx(t);
	drain();
	zassert_equal(ends + 1u, count_channel_events(CH, RADIANT_WIRE_EVENT_TX),
		      "the beacon did not finish");
	zassert_equal(0u, count_channel_events(CH, RADIANT_WIRE_EVENT_CHANNEL_COLLISION));
	zassert_equal((uint8_t)FAKE_RADIO_ARM_RX, (uint8_t)fake_radio_last_arm()->kind,
		      "the beacon's turnaround was lost");
	fake_radio_advance_past_close(t + RADIANT_TRANSFER_SLOT_REPLY_US +
				      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
	zassert_equal(t + PERIOD_US, send_staged());
	end_of_test();
}

/* Data the master sends too late for the kept slot waits for the next kept
 * one. One period on would be nearer, but the standby listeners are not there,
 * and the send would move the thinned grid to it for good. */
ZTEST(api, test_a_thinned_masters_late_data_waits_for_the_next_kept_slot)
{
	const struct fake_radio_arm *ack;
	uint8_t buf[8];
	radiant_time_t t0;
	radiant_time_t due;

	(void)master_with_next_slot_posted();
	zassert_ok(radiant_ant_master_slot_every_set(CH, EVERY));
	t0 = send_staged();
	due = t0 + EVERY * PERIOD_US;
	zassert_equal(due, staged_broadcast()->t_sync_at);

	fake_radio_advance_to(due - radiant_radio_caps_get()->min_arm_lead_us -
			      RADIANT_TRANSFER_ARM_SLACK_US / 2u);
	memcpy(buf, peer_payload, sizeof(buf));
	zassert_ok(radiant_ant_acknowledge_message_tx(CH, 8u, buf));
	ack = last_tx_with_ctrl(RADIANT_CTRL_ACK_DATA_OPEN);
	zassert_not_null(ack);
	zassert_equal(due + EVERY * PERIOD_US, ack->t_sync_at,
		      "the data went out %d us after the missed slot, off the kept grid",
		      (int)(ack->t_sync_at - due));
	fake_radio_advance_past_close(ack->t_sync_at + RADIANT_TRANSFER_SLOT_REPLY_US +
				      RADIANT_TRANSFER_ACK_GUARD_US + 99u);
	zassert_equal(due + 2u * EVERY * PERIOD_US, staged_broadcast()->t_sync_at);
	end_of_test();
}

/* An inbound burst that outlasts the next kept slot: the clock steps to the one
 * after it. One period on is off the thinned grid, and it would stay off. */
ZTEST(api, test_a_thinned_master_steps_over_a_long_burst_on_its_grid)
{
	radiant_time_t due;

	(void)master_with_next_slot_posted();
	zassert_ok(radiant_ant_master_slot_every_set(CH, EVERY));
	due = send_staged() + EVERY * PERIOD_US;
	zassert_equal(due, radiant_channel_next_slot(CH));

	radiant_channel_catch_up(CH, due + 1u);
	zassert_equal(due + EVERY * PERIOD_US, radiant_channel_next_slot(CH),
		      "the clock left the kept grid by %d us",
		      (int)(radiant_channel_next_slot(CH) - due));
	end_of_test();
}

/* A tracked window's burst air (radiant_ant_channel_burst_air_set()): 0 to 8
 * packets on any channel, assigned or not; the scheduler's tests cover the
 * booking it asks for (test_d2_burst_tail_*). */
ZTEST(api, test_burst_air_takes_zero_to_eight_packets)
{
	zassert_equal(RADIANT_WIRE_INVALID_MESSAGE,
		      radiant_ant_channel_burst_air_set(RADIANT_CHANNEL_COUNT, 3u));
	zassert_equal(RADIANT_WIRE_INVALID_PARAMETER_PROVIDED,
		      radiant_ant_channel_burst_air_set(CH, 9u));
	zassert_ok(radiant_ant_channel_burst_air_set(CH, 8u));
	zassert_ok(radiant_ant_channel_burst_air_set(CH, 3u));
	zassert_ok(radiant_ant_channel_burst_air_set(CH, 0u));
}

/* A refusal changes nothing, and an assign starts at every slot again. */
ZTEST(api, test_thinning_is_for_masters_and_ends_with_the_assignment)
{
	radiant_time_t t0;

	zassert_equal(RADIANT_WIRE_INVALID_MESSAGE,
		      radiant_ant_master_slot_every_set(RADIANT_CHANNEL_COUNT, 2u));
	zassert_equal(RADIANT_WIRE_CHANNEL_IN_WRONG_STATE,
		      radiant_ant_master_slot_every_set(CH, 2u), "unassigned");
	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE);
	zassert_equal(RADIANT_WIRE_CHANNEL_IN_WRONG_STATE,
		      radiant_ant_master_slot_every_set(CH, 2u), "a slave");
	(void)radiant_ant_channel_close(CH);
	fake_radio_advance(1000u);
	drain();
	zassert_ok(radiant_ant_channel_unassign(CH));

	(void)master_with_next_slot_posted();
	zassert_ok(radiant_ant_master_slot_every_set(CH, EVERY));
	zassert_equal(RADIANT_WIRE_INVALID_PARAMETER_PROVIDED,
		      radiant_ant_master_slot_every_set(CH, 0u));
	t0 = send_staged();
	zassert_equal(t0 + EVERY * PERIOD_US, send_staged(),
		      "a refused call changed the divisor");
	(void)radiant_ant_channel_close(CH);
	fake_radio_advance(1000u);
	drain();
	zassert_ok(radiant_ant_channel_unassign(CH));

	t0 = master_with_next_slot_posted();
	zassert_equal(t0 + PERIOD_US, send_staged());
	zassert_equal(t0 + 2u * PERIOD_US, send_staged(),
		      "the divisor outlived its assignment");
	end_of_test();
}

#if defined(CONFIG_RADIANT_SCHED_BOOKING) && defined(CONFIG_RADIANT_SCHED_TX_SHORT_LEAD) && \
	defined(CONFIG_RADIANT_TRANSFER_BURST_ACK_RESERVE)
/*
 * A 120 HZ MASTER ON THE MPSL GATE, AROUND A BURST (ADR 0021 decision 15).
 *
 * The gate places a receive with 24 ms of notice and a transmit with 3. The
 * master's slot after an inbound burst, and the slot its own burst opens in, were
 * chosen with the 24: on the air (2026-12-22) it was silent for four slots after
 * almost every burst it received, and for three before every one it sent.
 */
#define FAST_COUNTS 273u
#define FAST_US     ((radiant_time_t)radiant_channel_counts_to_us(FAST_COUNTS))
/* PLACE_LEAD 24000, or SHORT_LEAD 3000, + HEAD_MARGIN 250 + the nRF52's ARM_LEAD 328. */
#define FAST_LEAD_US    24578u
#define FAST_TX_LEAD_US 3578u
/* What the grant of a slot has grown to by the end of a three-packet burst. */
#define FAST_HELD_US    14000u

/* The master, its next slot staged, on the gate's leads. Returns its last slot;
 * its turnaround is closed unless `open`. */
static radiant_time_t fast_master_slot(uint16_t tx_lead_us, bool open)
{
	struct radiant_radio_caps *c;
	radiant_time_t             t;

	zassert_ok(radiant_ant_network_address_set(0u, ant_plus_key));
	open_master_on(CH, FAST_COUNTS, DEVNUM);
	(void)run_one_quiet_period();
	host_writes_broadcast();
	k_sched_lock();
	c = fake_radio_caps_mut();
	c->min_arm_lead_us = FAST_LEAD_US;
	c->min_arm_lead_in_grant_us = 328u;
	c->min_arm_lead_tx_us = tx_lead_us;
	c->max_window_us = 93000u;
	c->booking = true;
	c->follow_on_held_only = true;
	k_sched_unlock();
	fake_radio_set_held_until(last_tx_with_ctrl(RADIANT_CTRL_BROADCAST)->t_sync_at +
				  FAST_HELD_US);
	t = run_one_master_slot();
	if (!open) {
		fake_radio_advance_past_close(t + RADIANT_TRANSFER_SLOT_REPLY_US +
					      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
		drain();
	}
	return t;
}

/* A three-packet command into the turnaround. Returns how many slots after the
 * beacon it answered the master's next beacon is staged for. */
static uint32_t fast_slots_after_a_command(uint16_t tx_lead_us)
{
	const radiant_time_t         t_tx = fast_master_slot(tx_lead_us, true);
	const struct fake_radio_arm *tx;
	radiant_time_t               t = t_tx + RADIANT_TRANSFER_SLOT_REPLY_US;
	uint8_t                      frame[AIR_LEN];

	for (uint32_t i = 0u; i < 3u; i++) {
		uint8_t ctrl = 0u;

		zassert_ok(radiant_transfer_ctrl(i, i == 2u, false, &ctrl));
		(void)build_peer_frame(frame, ctrl, peer_payload);
		zassert_ok(fake_radio_air_frame(t, frame, AIR_LEN));
		fake_radio_advance_past_frame(t);
		tx = last_arm_of(FAKE_RADIO_ARM_TX);
		zassert_equal(radiant_ctrl_reply_for(ctrl), tx->body[BODY_CTRL],
			      "packet %u was not acknowledged", i);
		fake_radio_advance_past_tx(tx->t_sync_at);
		t = tx->t_sync_at + RADIANT_TRANSFER_NEXT_PACKET_US;
	}
	/* The window for a repeat of the last packet closes: the burst is over. */
	fake_radio_advance_to(t + RADIANT_TRANSFER_ACK_GUARD_US + 300u);
	drain();
	zassert_true(radiant_sched_pending(CH), "no slot was posted after the burst");
	tx = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
	zassert_false(tx->terminated, "the next beacon is not staged");
	zassert_equal(0u, (uint32_t)((tx->t_sync_at - t_tx) % FAST_US), "off the grid");
	return (uint32_t)((tx->t_sync_at - t_tx) / FAST_US);
}

/* The master's own two-packet burst, given with its next beacon staged. Returns how
 * many slots after its last beacon packet 0 goes. */
static uint32_t fast_slots_before_an_answer(uint16_t tx_lead_us)
{
	static uint8_t               blk[8] = { 0x21u, 0x13u, 0xCCu };
	const radiant_time_t         t_tx = fast_master_slot(tx_lead_us, false);
	const struct fake_radio_arm *tx;
	uint8_t                      ctrl = 0u;

	zassert_ok(radiant_transfer_ctrl(0u, false, true, &ctrl));
	zassert_ok(radiant_ant_burst_tx(CH, 8u, blk, RADIANT_ANT_BURST_SEGMENT_START));
	tx = last_tx_with_ctrl(ctrl);
	zassert_not_null(tx, "packet 0 was not armed");
	zassert_equal(0u, (uint32_t)((tx->t_sync_at - t_tx) % FAST_US), "off the grid");
	return (uint32_t)((tx->t_sync_at - t_tx) / FAST_US);
}

static void fast_end(void)
{
	fake_radio_set_held_until(0u);
	end_of_test();
}

ZTEST(api, test_a_120hz_master_beacons_in_the_slot_after_a_burst)
{
	zassert_equal(2u, fast_slots_after_a_command(FAST_TX_LEAD_US));
	fast_end();
}

ZTEST(api, test_a_120hz_masters_burst_takes_the_next_slot)
{
	zassert_equal(1u, fast_slots_before_an_answer(FAST_TX_LEAD_US));
	fast_end();
}

/* The short lead withdrawn (a contending stack): the full one, as before. */
ZTEST(api, test_a_120hz_master_keeps_the_full_lead_while_the_short_is_withdrawn)
{
	zassert_equal(5u, fast_slots_after_a_command(0u));
	fast_end();
	api_reset(false);
	zassert_equal(4u, fast_slots_before_an_answer(0u));
	fast_end();
}
#endif

#if defined(CONFIG_RADIANT_ANT_TX_SENT_HOOK)
/* radiant_ant_on_broadcast_sent(): what a slot carried, not what was queued. */
static uint32_t sent_calls;
static uint8_t  sent_last[8];

void radiant_ant_on_broadcast_sent(uint8_t channel, const uint8_t *payload)
{
	if (channel == CH) {
		sent_calls++;
		memcpy(sent_last, payload, sizeof(sent_last));
	}
}

static void host_writes(const uint8_t page[8])
{
	uint8_t buf[8];

	memcpy(buf, page, sizeof(buf));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      radiant_ant_broadcast_message_tx(CH, 8u, buf));
}

/* The next slot, and the 8 bytes the radio was armed with for it. */
static const uint8_t *one_slot_body(void)
{
	const struct fake_radio_arm *tx = last_tx_with_ctrl(RADIANT_CTRL_BROADCAST);
	radiant_time_t t = run_one_master_slot();

	fake_radio_advance_past_close(t + RADIANT_TRANSFER_SLOT_REPLY_US +
				      RADIANT_TRANSFER_ACK_GUARD_US + 9u);
	return &tx->body[BODY_D0];
}

/* Broadcast slots that ran and did not, from the mock's arm log. */
static uint32_t slots_that(bool went_out)
{
	uint32_t n = 0;

	for (uint32_t i = 0; i < fake_radio_arm_count(); i++) {
		const struct fake_radio_arm *arm = fake_radio_arm(i);

		if (arm != NULL && arm->kind == FAKE_RADIO_ARM_TX &&
		    arm->rc == RADIANT_RADIO_OK_RC && arm->terminated &&
		    arm->body[BODY_CTRL] == RADIANT_CTRL_BROADCAST &&
		    (arm->terminal_status == RADIANT_RADIO_STATUS_OK) == went_out) {
			n++;
		}
	}
	return n;
}

ZTEST(api, test_the_sent_hook_reports_what_the_slot_carried)
{
	static const uint8_t a[8] = { 2u, 1u, 0u, 0u, 0u, 0x30u, 0xF4u, 1u };
	static const uint8_t b[8] = { 2u, 2u, 0u, 0u, 0u, 0x30u, 0xF4u, 1u };
	const uint8_t *body;
	uint32_t before;

	sent_calls = 0;
	open_channel((uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER);
	host_writes(a);
	(void)one_slot_body();
	(void)one_slot_body();
	zassert_mem_equal(sent_last, a, 8u);

	/* A write after the slot was booked: the booked slot sends the old page,
	 * and the hook says so. */
	before = sent_calls;
	host_writes(b);
	zassert_equal(sent_calls, before, "a write alone is not a transmission");
	body = one_slot_body();
	zassert_equal(sent_calls, before + 1u);
	zassert_mem_equal(body, a, 8u, "the slot was not the one booked");
	zassert_mem_equal(sent_last, a, 8u, "the hook claimed the queued page");
	body = one_slot_body();
	zassert_mem_equal(body, b, 8u);
	zassert_mem_equal(sent_last, b, 8u);

	/* A slot the radio does not transmit reports nothing. */
	fake_radio_force_next_terminal(RADIANT_RADIO_STATUS_DENIED);
	for (int i = 0; i < 4; i++) {
		fake_radio_advance(PERIOD_US);
		drain();
	}
	zassert_true(slots_that(false) >= 1u, "no slot was refused");
	zassert_equal(sent_calls, slots_that(true),
		      "the hook counted %u, the radio transmitted %u", sent_calls,
		      slots_that(true));
	end_of_test();
}
#endif /* CONFIG_RADIANT_ANT_TX_SENT_HOOK */
