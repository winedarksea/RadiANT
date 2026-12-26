/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_two_masters.c - two of our own masters of one period, under the MPSL gate's
 * shape where the scheduler books (CONFIG_RADIANT_SCHED_BOOKING, as an image with
 * Bluetooth does) and on the direct backend elsewhere, and a slave that sends the first one acknowledged data (bench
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

#define TM_COUNTS   8070u
#define TM_DEV      5795u
#define TM_TT       5u
#define TM_AIR_LEN  15u
#define TM_SLOTS    24u
#define TM_MASTERS  4u
/* The window counted, in slots of the first: the fake radio logs 200 arms a run. */
#define TM_WINDOW(n) (((n) > 2u) ? TM_SLOTS / 2u : TM_SLOTS)
/* Preamble, body and CRC around the t_sync of a frame, and the interrupt. */
#define TM_LATE_US  110u

struct tm_result {
	uint32_t slots[TM_MASTERS]; /* beacons sent */
	uint32_t asked;       /* frames the slave sent */
	uint32_t acked;       /* acknowledged where the slave listens */
};

static const uint8_t tm_type[TM_MASTERS] = {0x78u, 0x1Eu, 0x0Bu, 0x79u};
static const uint8_t tm_rf[TM_MASTERS] = {57u, 39u, 57u, 57u};
/* The third at twice the rate: its slots and the others' keep their distance too. */
static const uint16_t tm_counts[TM_MASTERS] = {TM_COUNTS, TM_COUNTS, TM_COUNTS / 2u, TM_COUNTS};

#if defined(CONFIG_RADIANT_SCHED_BOOKING)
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
	/* A request's air around t_sync: 89 us of ramp, preamble and address and 250
	 * of head margin; 96 us of body and CRC, 250 of tail and 750 of end margin.
	 * MPSL's own gap between timeslots, 0.4 ms at most, is left out. */
	fake_radio_book_arbiter(339u, 1096u);
	fake_radio_book_arbiter_tx(true);
}
#endif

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
		ch = 0u;
		while (ch + 1u < TM_MASTERS && a->addr[4] != tm_type[ch]) {
			ch++;
		}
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
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
		if (fake_radio_is_idle() && fake_radio_book_due_within(2000u)) {
			fake_radio_fire_book_due();
		}
#endif
		tm_events(r, count);
		k_sched_unlock();
		(void)radiant_event_drain(0u);
		k_sleep(K_USEC(100));
	}
}

/* `offset` counts of start offset; 0: the stack chooses the phase. */
static void tm_open(uint8_t ch, uint16_t offset)
{
	zassert_ok(radiant_ant_channel_assign(ch, (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER,
					      0u, 0u));
	zassert_ok(radiant_ant_channel_id_set(ch, TM_DEV, tm_type[ch], TM_TT));
	zassert_ok(radiant_ant_channel_period_set(ch, tm_counts[ch]));
	zassert_ok(radiant_ant_channel_radio_freq_set(ch, tm_rf[ch]));
	zassert_ok(radiant_ant_channel_open_with_offset(ch, offset));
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

/* The other masters opened `off_us` after a slot of the first; TM_ALONE: no other. */
#define TM_ALONE UINT32_MAX
/* The smallest start offset, 31 us: a phase the application asks for. */
#define TM_ASKED 1u

static void tm_run(uint32_t off_us, bool asked, uint8_t n, struct tm_result *r)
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
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	tm_gate();
#endif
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
	tm_open(0u, 0u);
	t = radiant_radio_now() + period + 1000u;
	tm_run_to(t, r, false);
	zassert_true(tm_last != 0u, "the first master sent nothing");
	if (off_us != TM_ALONE) {
		/* A master's first slot is one period after its open, and the offset. */
		const uint32_t at = off_us - (asked ? 31u : 0u);

		tm_run_to(tm_last + at, r, false);
		if (off_us <= 1000u) {
			tm_run_to(tm_last + period + at, r, false);
		}
		for (uint8_t ch = 1u; ch < n; ch++) {
			tm_open(ch, asked ? TM_ASKED : 0u);
		}
	}
	/* Three periods to settle, then the window, ending between slots. */
	tm_run_to(tm_last + 3u * period + period / 2u, r, false);
	tm_run_to(radiant_radio_now() + TM_WINDOW(n) * period, r, true);
	zassert_true(fake_radio_event_count() < FAKE_RADIO_EVENT_LOG_MAX, "log full");

	for (uint8_t ch = 0u; ch < n; ch++) {
		if (ch == 0u || off_us != TM_ALONE) {
			(void)radiant_ant_channel_close(ch);
		}
	}
	tm_forget();
}

/*
 * What is sent and heard, by how far the second master is behind when the application
 * asks for that phase itself (a start offset): the edges of every band a sweep in steps
 * of 50 us found, both sides of each. The bench's predictions
 * (docs/evidence/bench/2026-12-26-two-masters-ble-runbook.md, section 2) are this table.
 * Two masters that share air for good cannot both be served, so a short number here is
 * the price of the phase the application chose. Without an offset the stack chooses:
 * the cases below.
 */
struct tm_row {
	uint32_t off_us;
	uint8_t  first;
	uint8_t  second;
	uint8_t  acked;
};

static const struct tm_row tm_rows[] = {
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	{50u, 24u, 0u, 12u},      {700u, 24u, 0u, 12u},     {1400u, 24u, 0u, 12u},
	{1450u, 24u, 24u, 0u},    {4000u, 24u, 24u, 0u},
	{4050u, 24u, 12u, 12u},   {4550u, 24u, 12u, 12u},
	{4600u, 24u, 0u, 12u},    {5950u, 24u, 0u, 12u},
	{6000u, 24u, 24u, 12u},   {26550u, 24u, 24u, 12u},
	/* One lead behind the first one's reply window: the second is booked, so the
	 * window stays whole (ADR 0021 decision 19). */
	{26600u, 24u, 24u, 12u},  {27050u, 24u, 24u, 12u},
	{27100u, 24u, 24u, 12u},  {240250u, 24u, 24u, 12u},
	{240300u, 0u, 24u, 0u},   {241700u, 0u, 24u, 0u},
	{241750u, 24u, 24u, 0u},  {244800u, 24u, 24u, 0u},
	{244850u, 0u, 24u, 0u},   {246250u, 0u, 24u, 0u},
#else
	{50u, 24u, 0u, 12u},      {400u, 24u, 0u, 12u},
	{450u, 24u, 24u, 12u},    {1750u, 24u, 24u, 12u},
	{1800u, 24u, 24u, 0u},    {2800u, 24u, 24u, 0u},
	{2850u, 24u, 24u, 12u},   {3300u, 24u, 24u, 12u},
	{3350u, 24u, 24u, 0u},    {3750u, 24u, 24u, 0u},
	{3800u, 24u, 12u, 12u},   {4150u, 24u, 12u, 12u},
	{4200u, 24u, 24u, 12u},   {245650u, 24u, 24u, 12u},
#if CONFIG_RADIANT_MASTER_REPLY_EARLY_US != 120
	/* Gone with radiant.api.reply_window's shorter reply window. */
	{245700u, 24u, 24u, 0u},  {245800u, 24u, 24u, 0u},
#endif
	{245850u, 0u, 24u, 0u},   {246250u, 0u, 24u, 0u},
#endif
};

ZTEST(api, test_two_masters_by_phase)
{
	struct tm_result r;

	for (size_t i = 0u; i < ARRAY_SIZE(tm_rows); i++) {
		const struct tm_row *w = &tm_rows[i];

		tm_run(w->off_us, true, 2u, &r);
		zassert_true(r.slots[0] == w->first && r.slots[1] == w->second &&
				     r.acked == w->acked,
			     "%u us: first sent %u, second %u, acknowledged %u; want %u, %u, %u",
			     w->off_us, r.slots[0], r.slots[1], r.acked, w->first, w->second,
			     w->acked);
	}
}

/* Opened off_us after the first's slot, with no phase asked for: everything is sent and
 * heard, by `n` masters. */
static void tm_all_served(uint32_t off_us, uint8_t n)
{
	struct tm_result r;

	tm_run(off_us, false, n, &r);
	for (uint8_t ch = 0u; ch < n; ch++) {
		const uint32_t want = TM_WINDOW(n) * TM_COUNTS / tm_counts[ch];

		zassert_true(r.slots[ch] + 1u >= want && r.slots[ch] <= want + 1u,
			     "opened %u us behind, %u masters: channel %u sent %u of %u",
			     off_us, n, ch, r.slots[ch], want);
	}
	zassert_equal(TM_WINDOW(n), r.slots[0], "opened %u us behind, %u masters: first sent %u",
		      off_us, n, r.slots[0]);
	zassert_equal(TM_WINDOW(n) / 2u, r.acked,
		      "opened %u us behind, %u masters: acknowledged %u of %u", off_us, n,
		      r.acked, r.asked);
}

/*
 * The bench fault of 2026-12-11 and 2026-12-26 (0 of 200 requests heard): a second master
 * opened a few milliseconds behind the first one stayed there, and the first was deaf.
 * Whenever the application opens it, both are served.
 */
ZTEST(api, test_two_masters_are_both_served_whenever_the_second_opens)
{
	for (size_t i = 0u; i < ARRAY_SIZE(tm_rows); i++) {
		tm_all_served(tm_rows[i].off_us, 2u);
	}
}

/* The third and the fourth find what the ones before them left, one with half the
 * others' period. */
ZTEST(api, test_four_masters_are_all_served)
{
	static const uint32_t off[] = {50u, 2500u, 5000u, 26600u, 123000u, 241000u, 245000u};

	for (size_t i = 0u; i < ARRAY_SIZE(off); i++) {
		tm_all_served(off[i], 3u);
		tm_all_served(off[i], 4u);
	}
}

#if defined(CONFIG_RADIANT_SCHED_BOOKING)
/* The control: where the slots are clear of each other, one master costs the
 * other nothing. At 6 and 12 ms the second one's slot lies inside one lead of
 * the first's, so it is only ever sent from a booking. */
ZTEST(api, test_two_masters_apart_are_both_served)
{
	static const uint32_t off[] = {TM_ALONE, 6000u, 12000u, 26000u, 120000u, 240000u};
	struct tm_result      r;

	for (size_t i = 0u; i < ARRAY_SIZE(off); i++) {
		tm_run(off[i], true, 2u, &r);
		zassert_equal(TM_SLOTS, r.slots[0], "first, %d us apart: %u slots",
			      (int)off[i], r.slots[0]);
		zassert_equal((off[i] == TM_ALONE) ? 0u : TM_SLOTS, r.slots[1],
			      "second, %d us apart: %u slots", (int)off[i], r.slots[1]);
		zassert_equal(TM_SLOTS / 2u, r.acked, "%d us apart: acknowledged %u of %u",
			      (int)off[i], r.acked, r.asked);
	}
}
#endif /* CONFIG_RADIANT_SCHED_BOOKING */
