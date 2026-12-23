/* SPDX-License-Identifier: Apache-2.0 */
/*
 * CONFIG_RADIANT_GATE_MPSL_TX_GROW: a transmit with a follow-on (a listening
 * master's slot: the frame, the slave reply window 2.19 ms after it, our
 * answer to a reply) is requested from MPSL for its own air only, and the
 * follow-on is asked for as an extension the moment the grant starts.
 *
 * Why: MPSL refuses a fixed request whole when any of it meets an activity
 * already in its timeline. A master's follow-on is ~4.5 ms of a ~6 ms request,
 * so beside a BLE advertiser a 120 Hz master lost about one frame in nine to
 * refusals (bench B0, 2026-12-20). What these pin:
 *   - the request is the transmit's own air (head, frame, tail, end margin);
 *   - START provokes TIMER0 at once, and TIMER0 asks for exactly the follow-on;
 *   - granted, the grant holds the follow-on and the reply window is served
 *     from it, with no new request;
 *   - refused, the frame keeps its air (nothing aborted), the reply window is
 *     refused synchronously, the grant ends at its own compare, and the next
 *     transmit is placed short again;
 *   - a transmit without a follow-on, and a window with one, are placed as
 *     before (whole), and nothing is asked at START.
 *
 * Compiled only into the radiant.gate.txg scenario (EXTEND, ADAPTIVE_LEAD and
 * TX_GROW on); every other gate case that does not place a transmit with a
 * follow-on runs there too, against the same gate.
 */

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <mpsl_timeslot.h>

#include "radiant_radio_nrf_gate.h"

#include "../../fake_radio.h"
#include "../fake_mpsl.h"
#include "../fake_swi.h"
#include "../gate_probe.h"

#if defined(CONFIG_RADIANT_GATE_MPSL_TX_GROW)

#define WORK_MS 20

/* The gate's margins, pinned (radiant_radio_nrf_gate_mpsl.c). */
#define HEAD_US      250u
#define TAIL_US      250u
#define FIXED_END_US 750u
#define REL_LEAD_US  30u

#define LEAD_US      500000u
#define FRAME_US     400u
/* A listening master's slot, as radiant_ant.c reserves it: the reply window
 * 2190 us after the frame, +-250, and the reserve for our answer to a reply
 * heard in it (API_FOLLOW_ON_MASTER_TX_US / _RX_US). */
#define REPLY_US     2190u
#define GUARD_US     250u
#define MRX_TAIL_US  150u
#define FO_MRX_US    (1560u + GUARD_US + 150u)
#define FO_TX_US     (REPLY_US + GUARD_US + 150u + FO_MRX_US)

static struct gate_probe    p;
static struct gate_probe_xt x;

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	gate_shutdown();
	k_msleep(WORK_MS);
	fake_radio_bring_up();
	fake_mpsl_reset();
	fake_backend_reset();
	fake_swi_reset();
	gate_probe_reset_elastic();
	zassert_equal(RADIANT_RADIO_OK_RC, gate_init(), "gate_init failed");
	k_msleep(WORK_MS);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_START),
		      "the bootstrap slot was not handed straight back");
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);
	gate_shutdown();
	k_msleep(WORK_MS);
}

ZTEST_SUITE(radiant_gate_txg, NULL, NULL, before, after, NULL);

static void assert_invariant(void)
{
	gate_probe_read(&p);
	zassert_equal(p.granted, p.grant_end_calls, "a hand-back was missed");
	zassert_false(p.hw_held, "the radio is still on loan");
	zassert_equal(0u, fake_mpsl_viol_end_when_ended(), "ended twice");
	zassert_equal(0u, fake_mpsl_viol_action_no_slot(), "action outside a slot");
	zassert_equal(0u, fake_mpsl_viol_low_prio_action(), "action from low priority");
}

/* Place [from, from + len] with a follow-on LEAD_US out; returns from. */
static radiant_time_t place(enum gate_op op, uint32_t len_us, uint16_t fo_us)
{
	const radiant_time_t from = radiant_radio_now() + LEAD_US;

	zassert_equal(GATE_PENDING,
		      gate_acquire(op, from, from + len_us, fo_us,
				   RADIANT_GATE_PRIO_HIGH),
		      "the operation was not placed");
	k_msleep(WORK_MS);
	return from;
}

/* START at the grant's start; returns the action START answered with. */
static uint8_t start_at(radiant_time_t from)
{
	fake_radio_advance_to(from - HEAD_US);
	return fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_START);
}

/* A transmit with a follow-on placed and started: the request is its own
 * air, and START has provoked the compare that asks for the rest. */
static radiant_time_t tx_started(void)
{
	const radiant_time_t t = place(GATE_OP_TX, FRAME_US, FO_TX_US);

	zassert_equal(HEAD_US + FRAME_US + TAIL_US + FIXED_END_US,
		      fake_mpsl_last_request()->params.normal.length_us,
		      "the transmit was not requested for its own air");
	gate_probe_xt_read(&x);
	zassert_equal(1u, x.txg_placed, NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE, start_at(t), NULL);
	gate_probe_xt_read(&x);
	zassert_equal(t + FRAME_US + TAIL_US, x.grant_end,
		      "the short grant does not end after the frame");
	zassert_true(x.xt_provoked, "START did not provoke the follow-on's extension");
	zassert_equal(fake_mpsl_timer0.counter + REL_LEAD_US, fake_mpsl_timer0.cc[0],
		      "the provoking compare is not just ahead of the count");
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_EXTEND,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0),
		      "the provoked compare did not ask MPSL");
	zassert_equal(FO_TX_US, fake_mpsl_last_extend_us(),
		      "the extension is not the follow-on");
	return t;
}

/* The reply window, armed after the frame. */
static enum gate_rc reply_window(radiant_time_t t)
{
	fake_radio_advance_to(t + FRAME_US + 100u);
	fake_mpsl_timer0.counter = HEAD_US + FRAME_US + 100u;
	return gate_acquire(GATE_OP_RX, t + REPLY_US - GUARD_US,
			    t + REPLY_US + GUARD_US + MRX_TAIL_US, FO_MRX_US,
			    RADIANT_GATE_PRIO_HIGH);
}

ZTEST(radiant_gate_txg, test_a_master_slot_grows_into_its_follow_on)
{
	const radiant_time_t t = tx_started();
	uint32_t             placed;

	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_EXTEND_SUCCEEDED), NULL);
	gate_probe_xt_read(&x);
	gate_probe_read(&p);
	zassert_equal(t + FRAME_US + FO_TX_US + TAIL_US, x.grant_end,
		      "the grant did not grow to the follow-on");
	zassert_equal(HEAD_US + FRAME_US + FO_TX_US + TAIL_US + FIXED_END_US,
		      p.granted_len_us, NULL);
	zassert_equal(p.granted_len_us - FIXED_END_US, fake_mpsl_timer0.cc[0],
		      "the ending compare did not move with the grant");
	zassert_equal(1u, x.xt_ok, NULL);

	placed = fake_mpsl_requests();
	zassert_equal(GATE_GRANTED, reply_window(t),
		      "the reply window was not served from the grown grant");
	zassert_equal(placed, fake_mpsl_requests(), "the reply window placed a request");
	gate_probe_xt_read(&x);
	zassert_false(x.xt_provoked, "asked again for air already held");

	gate_release();
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	k_msleep(WORK_MS);
	assert_invariant();
}

ZTEST(radiant_gate_txg, test_a_refused_follow_on_costs_the_window_not_the_frame)
{
	const radiant_time_t t = tx_started();
	const uint32_t       aborts = fake_radio_abort_calls();

	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_EXTEND_FAILED),
		      "a refused follow-on ended the grant under the frame");
	gate_probe_read(&p);
	gate_probe_xt_read(&x);
	zassert_true(p.granted_flag, "the frame's grant was dropped");
	zassert_equal(aborts, fake_radio_abort_calls(), "the frame was aborted");
	zassert_equal(1u, x.xt_failed, NULL);
	zassert_equal(0u, p.extends_failed, "counted as an elastic refusal");
	zassert_equal(t + FRAME_US + TAIL_US, x.grant_end, "held air grew without MPSL");
	zassert_equal(HEAD_US + FRAME_US + TAIL_US, fake_mpsl_timer0.cc[0],
		      "the grant's own end compare was not restored");
	zassert_equal(0u, fake_backend()->on_denied, "the frame was denied");

	/* The reply window lies past the grant: refused at once, nothing asked. */
	zassert_equal(GATE_DENIED, reply_window(t),
		      "a reply window past a refused follow-on was not refused");
	gate_probe_xt_read(&x);
	zassert_false(x.xt_provoked, "asked again after a refusal");
	zassert_equal(1u, x.xt_asked, NULL);

	/* The grant ends at its own compare, and the next slot is placed short. */
	fake_mpsl_timer0.counter = HEAD_US + FRAME_US + TAIL_US;
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	k_msleep(WORK_MS);
	assert_invariant();
	const radiant_time_t t2 = place(GATE_OP_TX, FRAME_US, FO_TX_US);

	gate_probe_xt_read(&x);
	zassert_equal(2u, x.txg_placed, NULL);
	zassert_equal(HEAD_US + FRAME_US + TAIL_US + FIXED_END_US,
		      fake_mpsl_last_request()->params.normal.length_us, NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE, start_at(t2), NULL);
	gate_probe_xt_read(&x);
	zassert_false(x.xt_refused, "a refusal outlived its grant");
	zassert_true(x.xt_provoked, NULL);
	gate_release();
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	k_msleep(WORK_MS);
	assert_invariant();
}

ZTEST(radiant_gate_txg, test_a_transmit_done_before_the_answer_still_ends)
{
	(void)tx_started();

	/* The frame is done and nothing follows: released while MPSL answers. */
	gate_release();
	fake_mpsl_timer0.counter = fake_mpsl_timer0.cc[0] + 10u;
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_EXTEND_SUCCEEDED),
		      "a released grant with a lost compare was left running");
	k_msleep(WORK_MS);
	assert_invariant();
}

ZTEST(radiant_gate_txg, test_a_transmit_without_a_follow_on_is_placed_whole)
{
	const radiant_time_t t = place(GATE_OP_TX, FRAME_US, 0u);

	zassert_equal(HEAD_US + FRAME_US + TAIL_US + FIXED_END_US,
		      fake_mpsl_last_request()->params.normal.length_us, NULL);
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE, start_at(t), NULL);
	gate_probe_xt_read(&x);
	zassert_equal(0u, x.txg_placed, NULL);
	zassert_false(x.xt_provoked, "a transmit with nothing to follow asked to grow");
	zassert_equal(0u, x.xt_want_len_us, NULL);
	zassert_equal(HEAD_US + FRAME_US + TAIL_US, fake_mpsl_timer0.cc[0],
		      "the compare is not the grant's own end");
	gate_release();
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	k_msleep(WORK_MS);
	assert_invariant();
}

ZTEST(radiant_gate_txg, test_a_window_with_a_follow_on_is_placed_whole)
{
	const radiant_time_t t = place(GATE_OP_RX, 500u, FO_MRX_US);

	zassert_equal(HEAD_US + 500u + FO_MRX_US + TAIL_US + FIXED_END_US,
		      fake_mpsl_last_request()->params.normal.length_us,
		      "a window was shortened");
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE, start_at(t), NULL);
	gate_probe_xt_read(&x);
	zassert_equal(0u, x.txg_placed, NULL);
	zassert_false(x.xt_provoked, "a window asked to grow at START");
	gate_release();
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	k_msleep(WORK_MS);
	assert_invariant();
}

/* A master's burst takes the slot its beacon was staged for (ADR 0021 decision
 * 15). MPSL cannot be asked for that air again, so the beacon's request serves the
 * burst's packet 0, and START asks for the burst's own follow-on. */
ZTEST(radiant_gate_txg, test_a_burst_takes_over_its_beacons_request)
{
	const uint16_t       fo = REPLY_US + GUARD_US + MRX_TAIL_US;
	const radiant_time_t t = place(GATE_OP_TX, FRAME_US, FO_TX_US);
	const uint32_t       placed = fake_mpsl_requests();

	gate_forget_pending();
	zassert_equal(GATE_PENDING,
		      gate_acquire(GATE_OP_TX, t, t + FRAME_US, fo, RADIANT_GATE_PRIO_HIGH),
		      "refused in the slot MPSL already holds for it");
	k_msleep(WORK_MS);
	zassert_equal(placed, fake_mpsl_requests(), "asked MPSL for its own air again");

	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE, start_at(t), NULL);
	gate_probe_read(&p);
	zassert_true(p.granted_flag, "the grant was handed back as nobody's");
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_EXTEND,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	zassert_equal(fo, fake_mpsl_last_extend_us(), "not the burst's follow-on");
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_NONE,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_EXTEND_SUCCEEDED), NULL);
	gate_probe_xt_read(&x);
	zassert_equal(t + FRAME_US + fo + TAIL_US, x.grant_end, NULL);
	gate_release();
	zassert_equal(MPSL_TIMESLOT_SIGNAL_ACTION_END,
		      fake_mpsl_signal(MPSL_TIMESLOT_SIGNAL_TIMER0), NULL);
	k_msleep(WORK_MS);
	assert_invariant();
}

#endif /* CONFIG_RADIANT_GATE_MPSL_TX_GROW */
