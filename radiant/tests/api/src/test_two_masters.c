/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_two_masters.c - two of our own masters of one period under the MPSL
 * gate's shape, and a slave that sends the first one acknowledged data (bench
 * 2026-12-11: a heart-rate strap with its running dynamics channel open beside
 * Bluetooth heard none of ten). Joins the api suite.
 *
 * The stack is real down to the HAL. The slave is modelled on the air: in every
 * second slot of the first master it answers the beacon
 * RADIANT_TRANSFER_SLOT_REPLY_US later, and what counts is whether our
 * acknowledgement went out RADIANT_TRANSFER_REPLY_US after its frame. Both
 * masters run on one clock, so the phase between them holds for a whole run.
 *
 * Clean-room; see docs/decisions.md#adr-0002.
 */

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <string.h>

#include "fake_radio.h"

#include "radiant_ant_internal.h"
#include "radiant_ant_priv.h"
#include <radiant/radiant_ant.h>
#include <radiant/radiant_channel.h>
#include <radiant/radiant_event.h>
#include <radiant/radiant_frame.h>
#include <radiant/radiant_sched.h>
#include <radiant/radiant_transfer.h>
#include <radiant/radiant_wire.h>

#if defined(CONFIG_RADIANT_SCHED_BOOKING)

#define TM_COUNTS   8070u
#define TM_DEV      5795u
#define TM_TT       5u
#define TM_AIR_LEN  15u
#define TM_SLOTS    24u
/* Preamble, body and CRC around the t_sync of a frame, and the interrupt. */
#define TM_LATE_US  110u

struct tm_result {
	uint32_t slots[2];    /* beacons sent */
	uint32_t asked;       /* frames the slave sent */
	uint32_t acked;       /* acknowledged where the slave listens */
};

static const uint8_t tm_type[2] = {0x78u, 0x1Eu};
static const uint8_t tm_rf[2] = {57u, 39u};

static void tm_gate(void)
{
	/* The MPSL gate's leads and its arbiter, as radiant/tests/pair_eq has
	 * them, less the options the strap's image does not set. */
	struct radiant_radio_caps *c = fake_radio_caps_mut();

	fake_radio_allow_inside_lead(true);
	c->min_arm_lead_us = 24578u;
	c->min_arm_lead_in_grant_us = 328u;
	c->min_arm_lead_elastic_us = 3578u;
	c->max_window_us = 93000u;
	c->booking = true;
	fake_radio_book_arbiter(250u, 1000u);
	fake_radio_book_arbiter_tx(true);
}

static uint32_t tm_seen;
static radiant_time_t tm_ack_at;
static radiant_time_t tm_last;

static void tm_events(struct tm_result *r, bool count)
{
	for (; tm_seen < fake_radio_event_count(); tm_seen++) {
		const struct fake_radio_event *e = fake_radio_event(tm_seen);
		const struct fake_radio_arm   *a;
		uint8_t                        ch;

		if (e->kind != FAKE_RADIO_ARM_TX || e->status != RADIANT_RADIO_STATUS_OK) {
			continue;
		}
		a = fake_radio_arm_for_op(e->op);
		ch = (a->addr[4] == tm_type[0]) ? 0u : 1u;
		if (a->body[1] != RADIANT_CTRL_BROADCAST) {
			if (count && ch == 0u && tm_ack_at != 0u &&
			    e->t_sync + 10u >= tm_ack_at && e->t_sync <= tm_ack_at + 10u) {
				r->acked++;
				tm_ack_at = 0u;
			}
			continue;
		}
		if (count) {
			r->slots[ch]++;
		}
		if (ch != 0u) {
			continue;
		}
		tm_last = e->t_sync;
		if (count && (r->slots[0] & 1u) != 0u) {
			const uint8_t f[TM_AIR_LEN] = {
				RADIANT_NET_ADDR_ANT_PLUS_0, RADIANT_NET_ADDR_ANT_PLUS_1,
				(uint8_t)TM_DEV, (uint8_t)(TM_DEV >> 8), tm_type[0], TM_TT,
				RADIANT_CTRL_BURST_LAST_SEQ0, 70u, 0xFFu, 0xFFu, 0xFFu,
				0xFFu, 1u, 0x4Au, 1u,
			};

			r->asked++;
			tm_ack_at = e->t_sync + RADIANT_TRANSFER_SLOT_REPLY_US +
				    RADIANT_TRANSFER_REPLY_US;
			zassert_equal(RADIANT_RADIO_OK_RC,
				      fake_radio_air_frame(e->t_sync +
							   RADIANT_TRANSFER_SLOT_REPLY_US,
							   f, TM_AIR_LEN));
		}
	}
}

static void tm_run_to(radiant_time_t t, struct tm_result *r, bool count)
{
	while (radiant_radio_now() < t) {
		const radiant_time_t due = MIN(fake_radio_next_due(), t);

		k_sched_lock();
		fake_radio_advance_to(MAX(MIN(due, radiant_radio_now() + 500u),
					  radiant_radio_now() + 1u));
		/* The gate's timer before a booking nothing is armed into. */
		if (fake_radio_is_idle() && fake_radio_book_due_within(2000u)) {
			fake_radio_fire_book_due();
		}
		tm_events(r, count);
		k_sched_unlock();
		(void)radiant_event_drain(0u);
		k_sleep(K_USEC(100));
	}
}

static void tm_open(uint8_t ch)
{
	zassert_ok(radiant_ant_channel_assign(ch, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER,
					      0u, 0u));
	zassert_ok(radiant_ant_channel_id_set(ch, TM_DEV, tm_type[ch], TM_TT));
	zassert_ok(radiant_ant_channel_period_set(ch, TM_COUNTS));
	zassert_ok(radiant_ant_channel_radio_freq_set(ch, tm_rf[ch]));
	zassert_ok(radiant_ant_channel_open(ch));
}

/*
 * Every channel gone, and the bookings with them: the scheduler drops a booking
 * once its air is over, and the next run's clock starts earlier than this one's
 * ends, so one left here would hold its place for a whole run.
 */
static void tm_forget(void)
{
	(void)radiant_ant_stack_reset();
	k_sched_lock();
	fake_radio_advance(400000u);
	(void)radiant_sched_tick();
	k_sched_unlock();
	(void)radiant_event_drain(0u);
}

/* The second master's slots `off_us` after the first's; TM_ALONE: no second. */
#define TM_ALONE UINT32_MAX

static void tm_run(uint32_t off_us, struct tm_result *r)
{
	static const uint8_t key[8] = {0xB9u, 0xA5u, 0x21u, 0xFBu,
				       0xBDu, 0x72u, 0xC3u, 0x45u};
	const uint32_t       period = radiant_channel_counts_to_us(TM_COUNTS);
	radiant_time_t       t;

	memset(r, 0, sizeof(*r));
	k_sched_lock();
	fake_radio_caps_preset_nrf();
	k_sched_unlock();
	tm_forget();
	k_sched_lock();
	fake_radio_reset();
	fake_radio_caps_mut()->min_arm_lead_us = 328u;
	fake_radio_caps_mut()->min_arm_lead_in_grant_us = 328u;
	tm_gate();
	fake_radio_set_tx_terminal_delay_us(TM_LATE_US);
	fake_radio_set_rx_frame_delay_us(TM_LATE_US);
	fake_radio_set_rx_terminal_delay_us(37u);
	(void)radiant_radio_init(radiant_sched_radio_cbs(), NULL);
	(void)radiant_radio_enable();
	k_sched_unlock();
	tm_seen = 0u;
	tm_ack_at = 0u;
	tm_last = 0u;

	zassert_ok(radiant_ant_network_address_set(0u, key));
	tm_open(0u);
	t = radiant_radio_now() + period + 1000u;
	tm_run_to(t, r, false);
	zassert_true(tm_last != 0u, "the first master sent nothing");
	if (off_us != TM_ALONE) {
		/* A master's first slot is one period after its open. */
		tm_run_to(tm_last + off_us, r, false);
		if (off_us <= 1000u) {
			tm_run_to(tm_last + period + off_us, r, false);
		}
		tm_open(1u);
	}
	/* Three periods to settle, then the window, ending between slots. */
	tm_run_to(tm_last + 3u * period + period / 2u, r, false);
	tm_run_to(radiant_radio_now() + TM_SLOTS * period, r, true);

	for (uint8_t ch = 0u; ch < 2u; ch++) {
		if (ch == 0u || off_us != TM_ALONE) {
			(void)radiant_ant_channel_close(ch);
		}
	}
	tm_forget();
}

/* The control: where the slots are clear of each other, one master costs the
 * other nothing. At 6 and 12 ms the second one's slot lies inside one lead of
 * the first's, so it is only ever sent from a booking. */
ZTEST(api, test_two_masters_apart_are_both_served)
{
	static const uint32_t off[] = {TM_ALONE, 6000u, 12000u, 26000u, 120000u, 240000u};
	struct tm_result      r;

	for (size_t i = 0u; i < ARRAY_SIZE(off); i++) {
		tm_run(off[i], &r);
		zassert_equal(TM_SLOTS, r.slots[0], "first, %d us apart: %u slots",
			      (int)off[i], r.slots[0]);
		zassert_equal((off[i] == TM_ALONE) ? 0u : TM_SLOTS, r.slots[1],
			      "second, %d us apart: %u slots", (int)off[i], r.slots[1]);
		zassert_equal(TM_SLOTS / 2u, r.acked, "%d us apart: acknowledged %u of %u",
			      (int)off[i], r.acked, r.asked);
	}
}

/*
 * KNOWN DEFECT (TODO.md, MPSL). The second master 3.9 ms behind: the scheduler
 * closes the first one's reply window 2076 us after its beacon to make room for
 * the second one's transmit, and the peer's frame comes at 2190 us. That
 * transmit is then refused, so its slot is lost as well. Expected to fail; when
 * it is fixed this case is reported as a failure, and the line above it goes.
 */
ZTEST_EXPECT_FAIL(api, test_two_masters_close_the_first_hears_its_peer);
ZTEST(api, test_two_masters_close_the_first_hears_its_peer)
{
	struct tm_result r;

	tm_run(3900u, &r);
	zassert_equal(TM_SLOTS / 2u, r.acked, "acknowledged %u of %u", r.acked, r.asked);
}

/* KNOWN DEFECT, as above. Closer than about 5.8 ms, the second one's air lies in
 * the grant the first asks for, so all its slots are refused, every period. */
ZTEST_EXPECT_FAIL(api, test_two_masters_close_the_second_sends);
ZTEST(api, test_two_masters_close_the_second_sends)
{
	struct tm_result r;

	tm_run(3000u, &r);
	zassert_true(r.slots[1] != 0u, "the second master sent none of %u", TM_SLOTS);
}
#endif /* CONFIG_RADIANT_SCHED_BOOKING */
